/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     AF_UNIX endpoints, connection queues and descriptor transfer
 */

#define _NTSYSTEM_
#include <wchar.h>
#include <stdio.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "inet.h"
#include "tmpfs.h"
#include "input.h"
#include "drm.h"
#include <ndk/kefuncs.h>

#define LX_NETLINK 16
#define LX_KOBJECT_UEVENT 15
#define LX_SEQPACKET 5
#define LX_CTRUNC 8
#define LX_CMSG_CLOEXEC 0x40000000
#define LX_RIGHTS_MAX 253
#define LX_BUFFER_SIZE 212992
#define LX_ALIGN(n) ALIGN_UP_BY(n, sizeof(SIZE_T))

typedef struct
{
    USHORT Family;
    CHAR Path[108];
    USHORT Length;
} LX_ADDRESS;

typedef struct
{
    ULONG Pid, Uid, Gid;
} LX_CREDENTIAL;

typedef struct
{
    SIZE_T Length;
    LONG Level, Type;
} LX_CONTROL;

/* Only fixed-width fields and indices appear in the shared transport. */
typedef struct
{
    ULONGLONG Id;
    ULONG Handle, Shared, Backing, Type, Flags, Socket;
} LX_RIGHT;

typedef struct
{
    ULONG Next, Length, Offset, Owner, Rights;
    LX_CREDENTIAL Credentials;
    LX_ADDRESS Source;
} LX_PACKET;

typedef struct
{
    ULONG Next;
    UCHAR Bytes[4092];
} LX_BLOCK;

typedef struct
{
    ULONGLONG Id, PeerId;
    ULONG Type, Owner, Alternate, Peer, Head, Tail, Bytes;
    ULONG Backlog, Pending, Next, Sequence;
    ULONG ReadLimit, WriteLimit, Filter, Instructions;
    BOOLEAN Bound, Listening, ReadClosed, WriteClosed, PassCred, Route;
    LX_ADDRESS Local, Remote;
    LX_CREDENTIAL Credentials, PeerCred;
} LX_ENDPOINT;

typedef struct
{
    ULONG Generation, Free, Used;
    LX_ENDPOINT Sockets[4096];
    LX_BLOCK Blocks[4096];
    LX_SESSION_FILES Files;
    LX_INPUT_SESSION Input;
    LX_DRM_SESSION Drm;
    LX_TMP_FS Tmp;
} LX_TRANSPORT;

static LX_TRANSPORT *Transport;
static HANDLE Mutant, Arena;
LUID LxLogon;
LX_SESSION_FILES *LxSessionFiles;
LX_INPUT_SESSION *LxInput;
LX_DRM_SESSION *LxDrm;

VOID
LxIpcLock(VOID)
{
    NtWaitForSingleObject(Mutant, FALSE, NULL);
}

VOID
LxIpcUnlock(VOID)
{
    NtReleaseMutant(Mutant, NULL);
}

static VOID
ObjectName(PUNICODE_STRING Name, PWSTR Buffer, ULONG Kind, ULONG Generation)
{
    _snwprintf(
        Buffer, 80, L"\\RPC Control\\LxIo-%lu-%08lx%08lx-%lu-%08lx",
        NtCurrentPeb()->SessionId, LxLogon.HighPart, LxLogon.LowPart, Kind, Generation);
    RtlInitUnicodeString(Name, Buffer);
}

NTSTATUS
LxInitializeIpc(VOID)
{
    TOKEN_STATISTICS Stats;
    HANDLE Token;
    ULONG Size;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Length;
    SIZE_T Bytes = sizeof(*Transport);
    NTSTATUS Status;

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQueryInformationToken(Token, TokenStatistics, &Stats, sizeof(Stats), &Size);
    NtClose(Token);
    if (!NT_SUCCESS(Status))
        return Status;
    LxLogon = Stats.AuthenticationId;
    ObjectName(&Name, Buffer, 0, 0);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_OPENIF | OBJ_INHERIT, NULL, NULL);
    Status = NtCreateMutant(&Mutant, SYNCHRONIZE, &Attributes, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;
    ObjectName(&Name, Buffer, 1, 0);
    LxIpcLock();
    Attributes.Attributes = OBJ_INHERIT;
    Status = NtOpenSection(&Arena, SECTION_MAP_READ | SECTION_MAP_WRITE, &Attributes);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        Length.QuadPart = Bytes;
        Status = NtCreateSection(
            &Arena, SECTION_MAP_READ | SECTION_MAP_WRITE, &Attributes, &Length, PAGE_READWRITE, SEC_COMMIT, NULL);
    }
    if (NT_SUCCESS(Status))
        Status = NtMapViewOfSection(
            Arena, NtCurrentProcess(), (PVOID *)&Transport, 0, 0, NULL, &Bytes, ViewShare, 0, PAGE_READWRITE);
    if (NT_SUCCESS(Status))
    {
        LxSessionFiles = &Transport->Files;
        LxInput = &Transport->Input;
        LxDrm = &Transport->Drm;
        LxTmp = &Transport->Tmp;
        Status = LxTmpInitialize();
    }
    LxIpcUnlock();
    return Status;
}

/* Waiters subscribe before inspecting readiness. Rotate the event on a
 * transition so a second waiter cannot clear another thread's wakeup. */
HANDLE
LxWatchChanges(VOID)
{
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Event = NULL;

    LxIpcLock();
    ObjectName(&Name, Buffer, 2, Transport->Generation);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_OPENIF, NULL, NULL);
    NtCreateEvent(&Event, SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
    LxIpcUnlock();
    return Event;
}

VOID
LxNotify(VOID)
{
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Event;

    LxIpcLock();
    ObjectName(&Name, Buffer, 2, Transport->Generation++);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    if (NT_SUCCESS(NtOpenEvent(&Event, EVENT_MODIFY_STATE, &Attributes)))
    {
        NtSetEvent(Event, NULL);
        NtClose(Event);
    }
    LxIpcUnlock();
}

static ULONG
ProcessId(VOID)
{
    return HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
}

static LONG
SleepSocket(LX_FILE *File, ULONG Flags)
{
    HANDLE Event;
    NTSTATUS Status;
    LARGE_INTEGER Interval;
    BOOLEAN Monitor = Transport->Sockets[File->Socket].Local.Family == LX_NETLINK;

    Interval.QuadPart = -LX_INPUT_INTERVAL;
    if ((File->State->Flags & LX_O_NONBLOCK) || (Flags & LX_DONTWAIT))
        return -11;
    if (LxInterrupted())
        return -4;
    Event = LxWatchChanges();
    if (!Event)
        return -12;
    LxIpcUnlock();
    Status = NtWaitForSingleObject(Event, TRUE, Monitor ? &Interval : NULL);
    NtClose(Event);
    LxIpcLock();
    if (LxInterrupted())
        return -4;
    return LxError(Status);
}

static ULONG
AllocateBlocks(ULONG Size)
{
    ULONG First = 0, *Link = &First, Id;
    LX_BLOCK *Block;

    while (Size)
    {
        if (Transport->Free)
        {
            Id = Transport->Free;
            Transport->Free = Transport->Blocks[Id].Next;
        }
        else if (Transport->Used + 1 < RTL_NUMBER_OF(Transport->Blocks))
            Id = ++Transport->Used;
        else
        {
            *Link = Transport->Free;
            Transport->Free = First;
            return 0;
        }
        *Link = Id;
        Block = &Transport->Blocks[Id];
        Link = &Block->Next;
        *Link = 0;
        Size -= min(Size, sizeof(Block->Bytes));
    }
    return First;
}

static VOID
FreeBlocks(ULONG Id)
{
    ULONG Next;
    while (Id)
    {
        Next = Transport->Blocks[Id].Next;
        Transport->Blocks[Id].Next = Transport->Free;
        Transport->Free = Id;
        Id = Next;
    }
}

static VOID
BlockIo(ULONG Id, ULONG Offset, PVOID Data, ULONG Length, BOOLEAN Write)
{
    ULONG Count;
    LX_BLOCK *Block;
    PUCHAR Bytes = Data;

    while (Length && Id)
    {
        Block = &Transport->Blocks[Id];
        if (Offset < sizeof(Block->Bytes))
        {
            Count = min(Length, sizeof(Block->Bytes) - Offset);
            if (Write)
                RtlCopyMemory(Block->Bytes + Offset, Bytes, Count);
            else
                RtlCopyMemory(Bytes, Block->Bytes + Offset, Count);
            Length -= Count;
            Bytes += Count;
            Offset = 0;
        }
        else
            Offset -= sizeof(Block->Bytes);
        Id = Block->Next;
    }
}

static LX_ENDPOINT *
Endpoint(ULONG Index, ULONGLONG Id)
{
    if (!Index || Index >= RTL_NUMBER_OF(Transport->Sockets) || Transport->Sockets[Index].Id != Id)
        return NULL;
    return &Transport->Sockets[Index];
}

static LX_ENDPOINT *
Peer(LX_ENDPOINT *Socket)
{
    return Endpoint(Socket->Peer, Socket->PeerId);
}

static VOID
SocketCredentials(LX_ENDPOINT *Socket)
{
    Socket->Credentials.Pid = LxGetPid();
    Socket->Credentials.Uid = LxUserId;
    Socket->Credentials.Gid = LxGroupId;
}

static ULONG
AllocateSocket(ULONG Type)
{
    LX_ENDPOINT *Socket;
    ULONG i;
    LUID Id;

    for (i = 1; i < RTL_NUMBER_OF(Transport->Sockets); ++i)
    {
        Socket = &Transport->Sockets[i];
        if (Socket->Id)
            continue;
        NtAllocateLocallyUniqueId(&Id);
        Socket->Id = ((ULONGLONG)(ULONG)Id.HighPart << 32) | Id.LowPart;
        Socket->Type = Type;
        Socket->Owner = ProcessId();
        Socket->Local.Family = 1;
        Socket->Local.Length = 2;
        Socket->ReadLimit = Socket->WriteLimit = LX_BUFFER_SIZE;
        SocketCredentials(Socket);
        return i;
    }
    return 0;
}

static VOID
SetPeer(LX_ENDPOINT *Socket, LX_ENDPOINT *Other)
{
    Socket->Peer = Other - Transport->Sockets;
    Socket->PeerId = Other->Id;
    Socket->Remote = Other->Local;
    Socket->PeerCred = Other->Credentials;
    Socket->Sequence++;
}

static LONG
InstallSocket(ULONG Index, ULONG Flags)
{
    LX_FILE *File;
    LONG Result = LxNewIpcFile(LxSocket, Flags & LX_O_NONBLOCK, 0, &File);

    if (Result)
        return Result;
    File->Socket = Index;
    File->Id = Transport->Sockets[Index].Id;
    return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

typedef struct
{
    USHORT Family, Pad;
    ULONG Port, Groups;
} LX_NETLINK_ADDRESS;

typedef struct
{
    USHORT Code;
    UCHAR True, False;
    ULONG Value;
} LX_FILTER;

static LONG
BindMonitor(LX_ENDPOINT *Socket, PVOID User, ULONG Length)
{
    LX_NETLINK_ADDRESS Address, Other;
    ULONG i, Port;

    if (Length < sizeof(Address))
        return -22;
    if (!FileCopyIn(&Address, User, sizeof(Address)))
        return -14;
    if (Address.Family != LX_NETLINK)
        return -22;
    if (!Socket->Route)
        LxScanInput();
    RtlCopyMemory(&Other, &Socket->Local, sizeof(Other));
    Port = Address.Port ? Address.Port : Socket->Bound ? Other.Port : LxGetPid();
    if (Socket->Bound && Port != Other.Port)
        return -22;
    for (i = 1; i < RTL_NUMBER_OF(Transport->Sockets); ++i)
    {
        LX_ENDPOINT *Entry = &Transport->Sockets[i];
        if (Entry == Socket || Entry->Route != Socket->Route || Entry->Local.Family != LX_NETLINK || !Entry->Bound)
            continue;
        RtlCopyMemory(&Other, &Entry->Local, sizeof(Other));
        if (Other.Port == Port)
        {
            if (Address.Port)
                return -98;
            Port = Port == (ULONG)LxGetPid() ? MAXULONG : Port - 1;
            i = 0;
        }
    }
    Address.Port = Port;
    Address.Pad = 0;
    RtlCopyMemory(&Socket->Local, &Address, sizeof(Address));
    Socket->Bound = TRUE;
    return 0;
}

/* Classic socket filter instructions used by udev subsystem and tag matches. */
static LONG
AttachFilter(LX_ENDPOINT *Socket, PVOID Data, ULONG Length)
{
    struct { USHORT Count; LX_FILTER *Code; } Program;
    LX_FILTER *Code;
    ULONG i, Size, Index;
    LONG Result = -22;

    if (Length != sizeof(Program))
        return -22;
    if (!FileCopyIn(&Program, Data, sizeof(Program)))
        return -14;
    if (!Program.Count || Program.Count > 4096)
        return -22;
    Size = Program.Count * sizeof(*Code);
    Code = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Code)
        return -12;
    if (!FileCopyIn(Code, Program.Code, Size))
    {
        Result = -14;
        goto Done;
    }
    for (i = 0; i < Program.Count; ++i)
    {
        switch (Code[i].Code)
        {
            case 0x20: /* LD W ABS */
            case 0x54: /* AND K */
            case 0x06: /* RET K */
                break;
            case 0x15: /* JEQ K */
            case 0x45: /* JSET K */
                if (i + 1 + max(Code[i].True, Code[i].False) >= Program.Count)
                    goto Done;
                break;
            default:
                goto Done;
        }
    }
    if (Code[Program.Count - 1].Code != 0x06)
        goto Done;
    Index = AllocateBlocks(Size);
    if (!Index)
    {
        Result = -12;
        goto Done;
    }
    BlockIo(Index, 0, Code, Size, TRUE);
    FreeBlocks(Socket->Filter);
    Socket->Filter = Index;
    Socket->Instructions = Program.Count;
    Result = 0;
Done:
    RtlFreeHeap(RtlGetProcessHeap(), 0, Code);
    return Result;
}

static ULONG
FilterMessage(LX_ENDPOINT *Socket, PUCHAR Data, ULONG Length)
{
    ULONG i, Value = 0;
    LX_FILTER Op;
    BOOLEAN Match;

    for (i = 0; i < Socket->Instructions; ++i)
    {
        BlockIo(Socket->Filter, i * sizeof(Op), &Op, sizeof(Op), FALSE);
        switch (Op.Code)
        {
            case 0x20:
                if (Length < 4 || Op.Value > Length - 4)
                    return 0;
                RtlCopyMemory(&Value, Data + Op.Value, sizeof(Value));
                Value = RtlUlongByteSwap(Value);
                break;
            case 0x54:
                Value &= Op.Value;
                break;
            case 0x15:
            case 0x45:
                Match = Op.Code == 0x15 ? Value == Op.Value : !!(Value & Op.Value);
                i += Match ? Op.True : Op.False;
                break;
            case 0x06:
                return min(Length, Op.Value);
        }
    }
    return Length;
}

static VOID
QueuePacket(LX_ENDPOINT *Socket, ULONG Index, LX_PACKET *Packet, PVOID Data)
{
    BlockIo(Index, 0, Packet, sizeof(*Packet), TRUE);
    BlockIo(Index, Packet->Offset, Data, Packet->Length, TRUE);
    if (Socket->Tail)
        BlockIo(Socket->Tail, 0, &Index, sizeof(Index), TRUE);
    else
        Socket->Head = Index;
    Socket->Tail = Index;
    Socket->Bytes += Packet->Length;
    Socket->Sequence++;
    LxNotify();
}

VOID
LxMulticast(ULONG Group, PVOID Data, ULONG Length)
{
    LX_NETLINK_ADDRESS Source = {LX_NETLINK, 0, 0, Group}, Address;
    LX_PACKET Packet = {0};
    ULONG i, Index;

    RtlCopyMemory(&Packet.Source, &Source, sizeof(Source));
    Packet.Source.Length = sizeof(Source);
    Packet.Offset = sizeof(Packet);
    for (i = 1; i < RTL_NUMBER_OF(Transport->Sockets); ++i)
    {
        LX_ENDPOINT *Socket = &Transport->Sockets[i];
        if (Socket->Route || !Socket->Bound || Socket->Local.Family != LX_NETLINK || Socket->ReadClosed)
            continue;
        RtlCopyMemory(&Address, &Socket->Local, sizeof(Address));
        if (!(Address.Groups & Group))
            continue;
        Packet.Length = FilterMessage(Socket, Data, Length);
        if (!Packet.Length || Socket->Bytes + Packet.Length > Socket->ReadLimit)
            continue;
        Index = AllocateBlocks(Packet.Offset + Packet.Length);
        if (Index)
            QueuePacket(Socket, Index, &Packet, Data);
    }
}

static LONG
RouteRequest(LX_ENDPOINT *Socket, LX_MESSAGE *Message, PUCHAR Data, ULONG Size)
{
    LX_NETLINK_ADDRESS Address = {LX_NETLINK};
    LX_PACKET Packet = {0};
    ULONG Index;
    LONG Result;
    PUCHAR Reply;

    if (Message->Name)
    {
        if (Message->NameLength < sizeof(Address))
            return -22;
        if (!FileCopyIn(&Address, Message->Name, sizeof(Address)))
            return -14;
        if (Address.Family != LX_NETLINK || Address.Port || Address.Groups)
            return -95;
    }
    if (!Socket->Bound)
    {
        Result = BindMonitor(Socket, &Address, sizeof(Address));
        if (Result)
            return Result;
    }
    RtlCopyMemory(&Address, &Socket->Local, sizeof(Address));
    Reply = RtlAllocateHeap(RtlGetProcessHeap(), 0, 65536);
    if (!Reply)
        return -12;
    Result = LxRouteDump(Data, Size, Address.Port, Reply, 65536);
    if (Result > 0)
    {
        Packet.Source.Family = LX_NETLINK;
        Packet.Source.Length = sizeof(Address);
        Packet.Offset = sizeof(Packet);
        Packet.Length = Result;
        Index = Socket->Bytes + Packet.Length <= Socket->ReadLimit ?
                AllocateBlocks(Packet.Offset + Packet.Length) : 0;
        if (Index)
            QueuePacket(Socket, Index, &Packet, Reply);
        Result = Index ? (LONG)Size : -105;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Reply);
    return Result;
}

static LONG
CreateSocket(ULONG Domain, ULONG Flags, ULONG Protocol, PLONG Pair)
{
    ULONG Type = Flags & ~LX_FD_FLAGS;
    ULONG Left, Right;
    LONG Fds[2], Result;

    if (Domain == LX_INET)
        return Pair ? -95 : LxInetCreate(Flags, Protocol);
    if (Domain == LX_NETLINK)
    {
        if (Pair)
            return -95;
        if (Protocol && Protocol != LX_KOBJECT_UEVENT)
            return -93;
        if (Type != LX_DGRAM && Type != 3)
            return -94;
    }
    else
    {
        if (Domain != 1)
            return -97;
        if (Protocol)
            return -93;
        if (Type != LX_STREAM && Type != LX_DGRAM && Type != LX_SEQPACKET)
            return -94;
    }
    LxIpcLock();
    Left = AllocateSocket(Type);
    if (Left && Domain == LX_NETLINK)
    {
        Transport->Sockets[Left].Route = !Protocol;
        Transport->Sockets[Left].Local.Family = LX_NETLINK;
        Transport->Sockets[Left].Local.Length = sizeof(LX_NETLINK_ADDRESS);
    }
    Result = Left ? InstallSocket(Left, Flags) : -23;
    if (Result < 0 && Left)
        RtlZeroMemory(&Transport->Sockets[Left], sizeof(LX_ENDPOINT));
    if (Pair && Result >= 0)
    {
        Fds[0] = Result;
        Right = AllocateSocket(Type);
        Result = Right ? InstallSocket(Right, Flags) : -23;
        if (Result >= 0)
        {
            Fds[1] = Result;
            SetPeer(&Transport->Sockets[Left], &Transport->Sockets[Right]);
            SetPeer(&Transport->Sockets[Right], &Transport->Sockets[Left]);
            Result = FileCopyOut(Pair, Fds, sizeof(Fds));
            if (Result)
                LxClose(Fds[1]);
        }
        else if (Right)
            RtlZeroMemory(&Transport->Sockets[Right], sizeof(LX_ENDPOINT));
        if (Result)
            LxClose(Fds[0]);
    }
    LxIpcUnlock();
    return Result;
}

static LONG
CopyAddress(LX_ADDRESS *Address, PVOID User, ULONG Size)
{
    ULONG i;

    if (Size < 2 || Size > 110)
        return -22;
    RtlZeroMemory(Address, sizeof(*Address));
    if (!FileCopyIn(Address, User, Size))
        return -14;
    if (Address->Family != 1)
        return -22;
    if (Address->Path[0])
    {
        for (i = 0; i < Size - 2 && Address->Path[i]; ++i)
            ;
        Size = min(i + 3, 110);
    }
    Address->Length = Size;
    return 0;
}

static LONG
ReturnAddress(LX_ADDRESS *Address, PVOID User, PULONG Length)
{
    ULONG Size, Actual = Address->Length;

    if (!User)
        return 0;
    if (!FileCopyIn(&Size, Length, sizeof(Size)) || FileCopyOut(User, Address, min(Size, Actual)))
        return -14;
    return FileCopyOut(Length, &Actual, sizeof(Actual));
}

/* A filesystem socket is a persistent rendezvous inode. The identifier
 * prevents a stale path from connecting to a reused transport slot. */
static LONG
AddressLookup(LX_ADDRESS *Address, LX_ENDPOINT **Result, BOOLEAN Bind)
{
    LX_ENDPOINT *Socket;
    ULONG i;
    CHAR Path[109];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE Handle;
    NTSTATUS Status;
    LONG Error;
    ULONGLONG Marker[2] = {0x4c58534f434b4554ULL, 0};

    if (!Address->Path[0])
    {
        for (i = 1; i < RTL_NUMBER_OF(Transport->Sockets); i++)
        {
            Socket = &Transport->Sockets[i];
            if (Socket->Bound && Socket->Local.Length == Address->Length &&
                RtlEqualMemory(Address, &Socket->Local, Address->Length))
            {
                if (Bind)
                    return -98;
                *Result = Socket;
                return 0;
            }
        }
        return Bind ? 0 : -111;
    }
    RtlCopyMemory(Path, Address->Path, sizeof(Address->Path));
    Path[108] = 0;
    Error = LxSocketPath(Path, &Name, Bind, &Marker[1], Bind ? (*Result)->Id : 0);
    if (!Error && !Name.Buffer)
        goto Lookup;
    if (Error)
        return Error;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateFile(
        &Handle, SYNCHRONIZE | (Bind ? FILE_WRITE_DATA : FILE_READ_DATA), &Attributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, Bind ? FILE_CREATE : FILE_OPEN,
        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    RtlFreeUnicodeString(&Name);
    if (!NT_SUCCESS(Status))
        return Status == STATUS_OBJECT_NAME_COLLISION ? -98 : LxError(Status);
    if (Bind)
    {
        Marker[1] = (*Result)->Id;
        Status = NtWriteFile(Handle, NULL, NULL, NULL, &Io, Marker, sizeof(Marker), NULL, NULL);
    }
    else
        Status = NtReadFile(Handle, NULL, NULL, NULL, &Io, Marker, sizeof(Marker), NULL, NULL);
    NtClose(Handle);
    if (!NT_SUCCESS(Status) || Io.Information != sizeof(Marker) || Marker[0] != 0x4c58534f434b4554ULL)
        return Bind ? -5 : -111;
Lookup:
    if (Bind)
        return 0;
    for (i = 1; i < RTL_NUMBER_OF(Transport->Sockets); ++i)
    {
        Socket = &Transport->Sockets[i];
        if (Socket->Bound && Socket->Id == Marker[1])
        {
            *Result = Socket;
            return 0;
        }
    }
    return -111;
}

static LONG
BindConnect(LX_FILE *File, LX_ENDPOINT *Socket, PVOID User, ULONG Size, BOOLEAN Bind)
{
    LX_ADDRESS Address;
    LX_ENDPOINT *Other = Socket, *Server;
    ULONG Index;
    LONG Result = CopyAddress(&Address, User, Size);

    if (Result)
        return Result;
    if (Bind && Socket->Bound)
        return -22;
    if (Bind && Size == 2)
    {
        CHAR Text[16];
        _snprintf(Text, sizeof(Text), "%05lx", (ULONG)Socket->Id & 0xfffff);
        RtlCopyMemory(Address.Path + 1, Text, 5);
        Address.Length = 8;
    }
    Result = AddressLookup(&Address, &Other, Bind);
    if (Result)
        return Result;
    if (Bind)
    {
        Socket->Bound = TRUE;
        Socket->Local = Address;
        return 0;
    }
    if (Other->Type != Socket->Type)
        return -91;
    if (Socket->Type == LX_DGRAM)
        SetPeer(Socket, Other);
    else
    {
        if (Socket->Peer)
            return -106;
        if (!Other->Listening)
            return -111;
        while (Other->Pending >= Other->Backlog)
        {
            ULONGLONG Id = Other->Id;
            Result = SleepSocket(File, 0);
            if (Result)
                return Result;
            if (Other->Id != Id || !Other->Listening)
                return -111;
        }
        Index = AllocateSocket(Socket->Type);
        if (!Index)
            return -23;
        Server = &Transport->Sockets[Index];
        Server->Local = Other->Local;
        Server->Owner = Other->Owner;
        Server->Credentials = Other->Credentials;
        Server->PassCred = Other->PassCred;
        SocketCredentials(Socket);
        SetPeer(Socket, Server);
        SetPeer(Server, Socket);
        if (Other->Tail)
            Transport->Sockets[Other->Tail].Next = Index;
        else
            Other->Head = Index;
        Other->Tail = Index;
        Other->Pending++;
        Other->Sequence++;
    }
    LxNotify();
    return 0;
}

static LONG
AcceptSocket(LX_FILE *File, LX_ENDPOINT *Socket, PVOID Address, PULONG Length, ULONG Flags)
{
    ULONG Index;
    LX_ENDPOINT *Server;
    LONG Result;

    if (!Socket->Listening || (Flags & ~LX_FD_FLAGS))
        return -22;
    while (!Socket->Head)
    {
        Result = SleepSocket(File, 0);
        if (Result)
            return Result;
    }
    Index = Socket->Head;
    Server = &Transport->Sockets[Index];
    Result = ReturnAddress(&Server->Remote, Address, Length);
    if (Result)
        return Result;
    Result = InstallSocket(Index, Flags);
    if (Result < 0)
        return Result;
    Server->Owner = ProcessId();
    Socket->Head = Server->Next;
    if (!Socket->Head)
        Socket->Tail = 0;
    Socket->Pending--;
    Server->Next = 0;
    LxNotify();
    return Result;
}

static HANDLE
OpenOwner(ULONG Pid)
{
    OBJECT_ATTRIBUTES Attributes;
    CLIENT_ID Client;
    HANDLE Handle;

    if (Pid == ProcessId())
        return NtCurrentProcess();
    Client.UniqueProcess = UlongToHandle(Pid);
    Client.UniqueThread = NULL;
    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    if (!NT_SUCCESS(NtOpenProcess(&Handle, PROCESS_DUP_HANDLE, &Attributes, &Client)))
        return NULL;
    return Handle;
}

static NTSTATUS
TransferHandle(HANDLE Source, HANDLE Handle, HANDLE Destination, PHANDLE Copy, BOOLEAN Consume, BOOLEAN Inherit)
{
    if (!Handle)
    {
        *Copy = NULL;
        return STATUS_SUCCESS;
    }
    return NtDuplicateObject(
        Source, Handle, Destination, Copy, 0, Inherit ? OBJ_INHERIT : 0,
        DUPLICATE_SAME_ACCESS | (Consume ? DUPLICATE_CLOSE_SOURCE : 0));
}

static VOID
DropHandle(HANDLE Owner, HANDLE Handle)
{
    HANDLE Copy;
    if (Handle && NT_SUCCESS(TransferHandle(Owner, Handle, NtCurrentProcess(), &Copy, TRUE, FALSE)))
        NtClose(Copy);
}

static LONG
SaveRight(LONG Fd, HANDLE Owner, LX_RIGHT *Right)
{
    LX_FILE *File = LxLookup(Fd);
    NTSTATUS Status;
    HANDLE Handle, Shared, Backing;

    if (!File)
        return -9;
    Status = LxEnsureMemfd(File);
    if (NT_SUCCESS(Status))
        Status = TransferHandle(NtCurrentProcess(), File->Handle, Owner, &Handle, FALSE, FALSE);
    if (NT_SUCCESS(Status))
    {
        Status = TransferHandle(NtCurrentProcess(), File->Shared, Owner, &Shared, FALSE, FALSE);
        if (!NT_SUCCESS(Status))
            DropHandle(Owner, Handle);
        else
        {
            Status = TransferHandle(NtCurrentProcess(), File->Backing, Owner, &Backing, FALSE, FALSE);
            if (!NT_SUCCESS(Status))
            {
                DropHandle(Owner, Handle);
                DropHandle(Owner, Shared);
                LxRelease(File);
                return LxError(Status);
            }
            Right->Backing = HandleToUlong(Backing);
            Right->Handle = HandleToUlong(Handle);
            Right->Shared = HandleToUlong(Shared);
            Right->Flags = File->Flags;
            Right->Type = File->Type;
            Right->Id = File->Id;
            Right->Socket = File->Socket;
        }
    }
    LxRelease(File);
    return LxError(Status);
}

static LONG
LoadRight(LX_RIGHT *Right, HANDLE Owner, BOOLEAN Peek, BOOLEAN Install, BOOLEAN CloseOnExec)
{
    HANDLE Handle, Shared, Backing;
    NTSTATUS Status;
    LX_FILE *File;

    Status = TransferHandle(Owner, UlongToHandle(Right->Handle), NtCurrentProcess(), &Handle, !Peek, TRUE);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Status = TransferHandle(Owner, UlongToHandle(Right->Shared), NtCurrentProcess(), &Shared, !Peek, TRUE);
    if (!NT_SUCCESS(Status))
    {
        if (Handle)
            NtClose(Handle);
        return LxError(Status);
    }
    Status = TransferHandle(Owner, UlongToHandle(Right->Backing), NtCurrentProcess(), &Backing, !Peek, TRUE);
    if (!NT_SUCCESS(Status))
    {
        if (Handle)
            NtClose(Handle);
        if (Shared)
            NtClose(Shared);
        return LxError(Status);
    }
    File = LxNewFile(Handle, Right->Flags, Right->Type, NULL);
    if (!File)
    {
        if (Handle)
            NtClose(Handle);
        if (Shared)
            NtClose(Shared);
        if (Backing)
            NtClose(Backing);
        return -12;
    }
    File->Backing = Backing;
    File->Id = Right->Id;
    File->Socket = Right->Socket;
    if (Shared && !NT_SUCCESS(LxAttachState(File, Shared)))
    {
        LxRelease(File);
        return -12;
    }
    if (!Install)
    {
        LxRelease(File);
        return 0;
    }
    if (File->Type == LxSocket)
    {
        LX_ENDPOINT *Socket = Endpoint(File->Socket, File->Id);
        if (Socket && Socket->Owner != ProcessId())
        {
            Socket->Alternate = Socket->Owner;
            Socket->Owner = ProcessId();
        }
    }
    return LxInstall(File, 0, FALSE, CloseOnExec);
}

static LONG
ParseControl(LX_MESSAGE *Message, PLONG Fds, PULONG Count)
{
    SIZE_T Position = 0, Size;
    LX_CONTROL Control;
    LX_CREDENTIAL Cred;
    PUCHAR Data;

    *Count = 0;
    while (Message->ControlLength - Position >= sizeof(Control))
    {
        if (!FileCopyIn(&Control, Message->Control + Position, sizeof(Control)))
            return -14;
        if (Control.Length < sizeof(Control) || Control.Length > Message->ControlLength - Position)
            return -22;
        Size = Control.Length - sizeof(Control);
        Data = Message->Control + Position + sizeof(Control);
        if (Control.Level == 1)
        {
            if (Control.Type == 1)
            {
                if (Size / sizeof(LONG) > LX_RIGHTS_MAX - *Count || Size % sizeof(LONG))
                    return -22;
                if (!FileCopyIn(Fds + *Count, Data, Size))
                    return -14;
                *Count += Size / sizeof(LONG);
            }
            else if (Control.Type == 2)
            {
                if (Size != sizeof(Cred))
                    return -22;
                if (!FileCopyIn(&Cred, Data, Size))
                    return -14;
                if (Cred.Pid != LxGetPid() || Cred.Uid != LxUserId || Cred.Gid != LxGroupId)
                    return -1;
            }
            else
                return -22;
        }
        if (LX_ALIGN(Control.Length) >= Message->ControlLength - Position)
            break;
        Position += LX_ALIGN(Control.Length);
    }
    return 0;
}

static VOID
AddControl(LX_MESSAGE *Message, SIZE_T Capacity, ULONG Type, PVOID Data, ULONG Size)
{
    LX_CONTROL Control;
    PUCHAR Out = Message->Control + Message->ControlLength;

    Control.Length = sizeof(Control) + Size;
    Control.Level = 1;
    Control.Type = Type;
    if (Capacity - Message->ControlLength < Control.Length || FileCopyOut(Out, &Control, sizeof(Control)) ||
        FileCopyOut(Out + sizeof(Control), Data, Size))
        Message->Flags |= LX_CTRUNC;
    else
        Message->ControlLength = min(Capacity, Message->ControlLength + LX_ALIGN(Control.Length));
}

static VOID
ReceiveRights(ULONG Index, LX_PACKET *Packet, LX_MESSAGE *Message, SIZE_T Capacity, ULONG Flags)
{
    ULONG i, Count = 0, Limit = 0;
    LONG Fds[LX_RIGHTS_MAX];
    BOOLEAN Peek = !!(Flags & LX_PEEK);
    HANDLE Owner;
    LX_RIGHT Right;
    LONG Fd;

    if (!Packet->Rights)
        return;
    if (Message && Capacity - Message->ControlLength >= sizeof(LX_CONTROL))
        Limit = min(LX_RIGHTS_MAX, (Capacity - Message->ControlLength - sizeof(LX_CONTROL)) / sizeof(LONG));
    Owner = OpenOwner(Packet->Owner);
    if (Owner)
    {
        for (i = 0; i < Packet->Rights; ++i)
        {
            if (Peek && Count >= Limit)
                break;
            BlockIo(Index, sizeof(*Packet) + i * sizeof(Right), &Right, sizeof(Right), FALSE);
            Fd = LoadRight(&Right, Owner, Peek, Count < Limit, !!(Flags & LX_CMSG_CLOEXEC));
            if (Fd >= 0 && Count < Limit)
                Fds[Count++] = Fd;
        }
        if (Owner != NtCurrentProcess())
            NtClose(Owner);
    }
    if (Message)
    {
        if (Count < Packet->Rights)
            Message->Flags |= LX_CTRUNC;
        if (Count)
            AddControl(Message, Capacity, 1, Fds, Count * sizeof(LONG));
    }
    if (!Peek)
        Packet->Rights = 0;
}

static VOID
DiscardQueue(LX_ENDPOINT *Socket)
{
    ULONG Index;
    LX_PACKET Packet;

    while ((Index = Socket->Head))
    {
        if (Socket->Listening)
        {
            LX_ENDPOINT *Server = &Transport->Sockets[Index];
            Socket->Head = Server->Next;
            DiscardQueue(Server);
            RtlZeroMemory(Server, sizeof(*Server));
        }
        else
        {
            BlockIo(Index, 0, &Packet, sizeof(Packet), FALSE);
            Socket->Head = Packet.Next;
            ReceiveRights(Index, &Packet, NULL, 0, 0);
            FreeBlocks(Index);
        }
    }
    Socket->Bytes = Socket->Tail = Socket->Pending = 0;
}

/* The parent publishes the child's native PID before releasing the
 * transport lock. Either side can then close its unused socketpair end
 * before the other process has entered recvmsg. */
VOID
LxForkSocket(LX_FILE *File, ULONG Pid)
{
    LX_ENDPOINT *Socket = Endpoint(File->Socket, File->Id);
    if (Socket && Socket->Owner == ProcessId())
        Socket->Alternate = Pid;
}

VOID
LxCloseSocket(LX_FILE *File)
{
    OBJECT_BASIC_INFORMATION Info;
    LX_ENDPOINT *Socket;

    if (!File->Socket)
        return;
    LxIpcLock();
    Socket = Endpoint(File->Socket, File->Id);
    if (Socket && NT_SUCCESS(NtQueryObject(File->Handle, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
        Info.HandleCount)
    {
        if (Info.HandleCount == 1)
        {
            DiscardQueue(Socket);
            FreeBlocks(Socket->Filter);
            RtlZeroMemory(Socket, sizeof(*Socket));
            LxNotify();
        }
        else if (Socket->Owner == ProcessId() && Socket->Alternate)
        {
            Socket->Owner = Socket->Alternate;
            Socket->Alternate = 0;
        }
        else if (Socket->Alternate == ProcessId())
            Socket->Alternate = 0;
    }
    NtClose(File->Handle);
    File->Handle = NULL;
    LxIpcUnlock();
}

LONG
LxSocketEvents(LX_FILE *File, PULONG Available, PULONG Sequence, LX_WAIT_SET *Set)
{
    LX_ENDPOINT *Socket, *Other;
    LX_PACKET Packet;
    LONG Result = 0;

    if (!File->Socket)
        return LxInetEvents(File, Available, Sequence, Set);
    LxIpcLock();
    Socket = Endpoint(File->Socket, File->Id);
    if (!Socket)
        Result = LX_POLLERR;
    else
    {
        if (Socket->Local.Family == LX_NETLINK && !Socket->Route)
        {
            if (Set)
                Set->Rescan = TRUE;
            LxScanInput();
        }
        if (Sequence)
            *Sequence = Socket->Sequence;
        if (Socket->Head)
            Result |= LX_POLLIN | LX_POLLRDNORM;
        if (!Socket->Listening)
        {
            *Available = Socket->Bytes;
            if (Socket->Type != LX_STREAM && Socket->Head)
            {
                BlockIo(Socket->Head, 0, &Packet, sizeof(Packet), FALSE);
                *Available = Packet.Length;
            }
            Other = Peer(Socket);
            if (Socket->ReadClosed || (Other && Other->WriteClosed) || (Socket->Peer && !Other))
                Result |= LX_POLLIN | LX_POLLRDNORM | LX_POLLRDHUP;
            if ((Socket->Peer && !Other) || (Socket->ReadClosed && Socket->WriteClosed))
                Result |= LX_POLLHUP;
            if (!Other || Other->Bytes < min(Other->ReadLimit, Socket->WriteLimit))
                Result |= LX_POLLOUT | LX_POLLWRNORM;
        }
    }
    LxIpcUnlock();
    return Result;
}

static LONG
SendPacket(LX_FILE *File, LX_ENDPOINT *Socket, LX_MESSAGE *Message, ULONG Flags, PUCHAR Data, ULONG Size)
{
    LX_ENDPOINT *Other = Peer(Socket);
    LX_PACKET Packet = {0};
    LX_RIGHT Right = {0};
    LX_ADDRESS Address;
    ULONG Count, Space, Index, i;
    LONG Fds[LX_RIGHTS_MAX], Result;
    HANDLE Owner;
    ULONGLONG Id;

    Result = ParseControl(Message, Fds, &Count);
    if (Result)
        return Result;
    if (Message->Name)
    {
        if (Socket->Type != LX_DGRAM)
            return -106;
        Result = CopyAddress(&Address, Message->Name, Message->NameLength);
        if (!Result)
            Result = AddressLookup(&Address, &Other, FALSE);
        if (Result)
            return Result;
        if (Other->Type != LX_DGRAM)
            return -91;
    }
    if (!Other)
        return Socket->Type == LX_DGRAM ? -89 : -32;
    if (!Size && Socket->Type == LX_STREAM)
        return 0;
    Id = Other->Id;
    for (;;)
    {
        if (Other->Id != Id || Socket->WriteClosed || Other->ReadClosed)
            return -32;
        Space = min(Other->ReadLimit, Socket->WriteLimit);
        if (Size > Space && Socket->Type != LX_STREAM)
            return -90;
        Space -= min(Space, Other->Bytes);
        if (Space && (Size <= Space || Socket->Type == LX_STREAM))
            break;
        Result = SleepSocket(File, Flags);
        if (Result)
            return Result;
    }
    Size = min(Size, Space);
    Packet.Length = Size;
    Packet.Offset = sizeof(Packet) + Count * sizeof(Right);
    Packet.Source = Socket->Local;
    Packet.Credentials.Pid = LxGetPid();
    Packet.Credentials.Uid = LxUserId;
    Packet.Credentials.Gid = LxGroupId;
    Index = AllocateBlocks(Packet.Offset + Size);
    if (!Index)
        return -11;
    if (Count)
    {
        /* Escrow duplicates in the destination process. A different reader
         * after fork takes ownership with DUPLICATE_CLOSE_SOURCE. */
        Packet.Owner = Other->Owner;
        if (Packet.Owner == ProcessId() && Other->Alternate)
            Packet.Owner = Other->Alternate;
        Owner = OpenOwner(Packet.Owner);
        if (!Owner && Other->Alternate)
        {
            Packet.Owner = Packet.Owner == Other->Owner ? Other->Alternate : Other->Owner;
            Owner = OpenOwner(Packet.Owner);
        }
        if (!Owner)
        {
            FreeBlocks(Index);
            return -32;
        }
        for (i = 0; i < Count; ++i)
        {
            Result = SaveRight(Fds[i], Owner, &Right);
            if (Result)
                break;
            BlockIo(Index, sizeof(Packet) + i * sizeof(Right), &Right, sizeof(Right), TRUE);
            Packet.Rights++;
        }
        if (Owner != NtCurrentProcess())
            NtClose(Owner);
        if (Result)
        {
            ReceiveRights(Index, &Packet, NULL, 0, 0);
            FreeBlocks(Index);
            return Result;
        }
    }
    QueuePacket(Other, Index, &Packet, Data);
    return Size;
}

static LONG
ReceivePacket(LX_FILE *File, LX_ENDPOINT *Socket, LX_MESSAGE *Message, ULONG Flags, PUCHAR Data, ULONG Size)
{
    LX_ENDPOINT *Other;
    ULONG Index, Length, Total = 0;
    SIZE_T Capacity = Message->ControlLength;
    BOOLEAN Peek = !!(Flags & LX_PEEK), Stop;
    LONG Result;
    LX_PACKET Packet;

    Message->Flags = 0;
    Message->ControlLength = 0;
    if (Socket->Listening || (!Socket->Peer && Socket->Type != LX_DGRAM && Socket->Local.Family != LX_NETLINK))
        return -107;
    if (!Size && Socket->Type == LX_STREAM)
        return 0;
    if (Socket->Owner != ProcessId())
    {
        Socket->Alternate = Socket->Owner;
        Socket->Owner = ProcessId();
    }
    while (!Socket->Head)
    {
        if (Socket->Local.Family == LX_NETLINK && !Socket->Route)
        {
            LxScanInput();
            if (Socket->Head)
                break;
        }
        Other = Peer(Socket);
        if (Socket->ReadClosed || (Socket->Peer && (!Other || Other->WriteClosed)))
            return 0;
        Result = SleepSocket(File, Flags);
        if (Result)
            return Result;
    }
    Index = Socket->Head;
    do
    {
        BlockIo(Index, 0, &Packet, sizeof(Packet), FALSE);
        if (Total && Packet.Rights && Socket->Type == LX_STREAM)
            break;
        Length = min(Packet.Length, Size - Total);
        BlockIo(Index, Packet.Offset, Data + Total, Length, FALSE);
        if (!Total)
        {
            if (Message->Name)
            {
                Result = ReturnAddress(&Packet.Source, Message->Name, &Message->NameLength);
                if (Result)
                    return Result;
            }
            if (Socket->PassCred)
                AddControl(Message, Capacity, 2, &Packet.Credentials, sizeof(Packet.Credentials));
        }
        Stop = Packet.Rights || Socket->Type != LX_STREAM;
        ReceiveRights(Index, &Packet, Message, Capacity, Flags);
        Total += Length;
        if (Socket->Type != LX_STREAM && Length < Packet.Length)
        {
            Message->Flags |= LX_TRUNC;
            if (Flags & LX_TRUNC)
                Total = Packet.Length;
        }
        if (!Peek)
        {
            if (Length < Packet.Length && Socket->Type == LX_STREAM)
            {
                Packet.Offset += Length;
                Packet.Length -= Length;
                Socket->Bytes -= Length;
                BlockIo(Index, 0, &Packet, sizeof(Packet), TRUE);
                break;
            }
            Socket->Bytes -= Packet.Length;
            Socket->Head = Packet.Next;
            if (!Socket->Head)
                Socket->Tail = 0;
            FreeBlocks(Index);
        }
        Index = Packet.Next;
    } while (Index && !Stop && Total < Size);
    if (!Peek)
    {
        Other = Peer(Socket);
        if (Other)
            Other->Sequence++;
        LxNotify();
    }
    return Total;
}

static LONG
MessageIo(LX_FILE *File, LX_MESSAGE *Message, ULONG Flags, BOOLEAN Write)
{
    LX_IOVEC *Io;
    LX_ENDPOINT *Socket;
    PUCHAR Data;
    ULONG Length = 0, i, Size;
    LONG Result = -14;
    ULONG Limit = LX_BUFFER_SIZE;

    if (Message->Count > 1024)
        return -90;
    Io = RtlAllocateHeap(RtlGetProcessHeap(), 0, max(1, Message->Count) * sizeof(*Io));
    if (!Io)
        return -12;
    if (Message->Count && !FileCopyIn(Io, Message->Io, sizeof(*Io) * Message->Count))
        goto Done;
    for (i = 0; i < Message->Count; ++i)
    {
        if (Io[i].Length > MAXLONG - Length)
        {
            Result = -22;
            goto Done;
        }
        if (!LxAccessible(Io[i].Base, Io[i].Length, !Write))
            goto Done;
        Length += Io[i].Length;
    }
    if (!Write && Message->ControlLength && !LxAccessible(Message->Control, Message->ControlLength, TRUE))
        goto Done;
    Data = RtlAllocateHeap(RtlGetProcessHeap(), 0, max(1, min(Length, Limit)));
    if (!Data)
    {
        Result = -12;
        goto Done;
    }
    Size = 0;
    if (Write)
    {
        for (i = 0; i < Message->Count && Size < Limit; ++i)
        {
            ULONG Part = min(Io[i].Length, Limit - Size);
            if (Part && !FileCopyIn(Data + Size, Io[i].Base, Part))
                goto FreeData;
            Size += Part;
        }
    }
    if (!File->Socket)
        Result = LxInetMessage(File, Message, Flags, Write, Data, min(Length, Limit));
    else
    {
        LxIpcLock();
        Socket = Endpoint(File->Socket, File->Id);
        if (!Socket)
            Result = -9;
        else if (Write && Socket->Local.Family == LX_NETLINK)
            Result = Socket->Route ? RouteRequest(Socket, Message, Data, Size) : -95;
        else if (Write && Length > Limit && Socket->Type != LX_STREAM)
            Result = -90;
        else if (Write)
            Result = SendPacket(File, Socket, Message, Flags, Data, Size);
        else
            Result = ReceivePacket(File, Socket, Message, Flags, Data, min(Length, Limit));
        LxIpcUnlock();
    }
    if (Write && Result == -32 && !(Flags & 0x4000))
        LxBrokenPipe();
    if (!Write && Result > 0)
    {
        Length = min(Length, (ULONG)Result);
        for (i = 0; i < Message->Count && Size < Length; ++i)
        {
            ULONG Part = min(Io[i].Length, Length - Size);
            if (Part && FileCopyOut(Io[i].Base, Data + Size, Part))
            {
                Result = -14;
                break;
            }
            Size += Part;
        }
    }
FreeData:
    RtlFreeHeap(RtlGetProcessHeap(), 0, Data);
Done:
    RtlFreeHeap(RtlGetProcessHeap(), 0, Io);
    return Result;
}

LONG
LxSocketIo(LX_FILE *File, LX_IOVEC *Vector, ULONG Count, BOOLEAN Write)
{
    LX_MESSAGE Message = {0};
    Message.Io = Vector;
    Message.Count = Count;
    return MessageIo(File, &Message, 0, Write);
}

static LONG
SocketOption(LX_ENDPOINT *Socket, BOOLEAN Set, ULONG Level, ULONG Name, PVOID Data, ULONG_PTR Length)
{
    ULONG Value = 0, Size, Bytes = sizeof(Value);
    PVOID Source = &Value;

    if (Level != 1)
        return -92;
    if (!Set && Name == 26 && Socket->Local.Family == LX_NETLINK)
    {
        LX_FILTER Op;
        ULONG i;
        if (!FileCopyIn(&Size, (PVOID)Length, sizeof(Size)))
            return -14;
        if (Size && Size < Socket->Instructions)
            return -22;
        for (i = 0; Size && i < Socket->Instructions; ++i)
        {
            BlockIo(Socket->Filter, i * sizeof(Op), &Op, sizeof(Op), FALSE);
            if (FileCopyOut((LX_FILTER *)Data + i, &Op, sizeof(Op)))
                return -14;
        }
        return FileCopyOut((PVOID)Length, &Socket->Instructions, sizeof(ULONG));
    }
    if (Set)
    {
        if (Socket->Local.Family == LX_NETLINK)
        {
            if (Name == 26)
                return AttachFilter(Socket, Data, Length);
            if (Name == 27)
            {
                if (!Socket->Filter)
                    return -2;
                FreeBlocks(Socket->Filter);
                Socket->Filter = Socket->Instructions = 0;
                return 0;
            }
            if (Name == 33)
                Name = 8;
        }
        if (Length < sizeof(Value))
            return -22;
        if (!FileCopyIn(&Value, Data, sizeof(Value)))
            return -14;
        switch (Name)
        {
            case 7:
            case 8:
                Value = 2 * min(Value, LX_BUFFER_SIZE / 2);
                if (Name == 7)
                    Socket->WriteLimit = max(4608, Value);
                else
                    Socket->ReadLimit = max(2304, Value);
                LxNotify();
                return 0;
            case 16:
                Socket->PassCred = !!Value;
                return 0;
            default:
                return -92;
        }
    }
    if (!FileCopyIn(&Size, (PVOID)Length, sizeof(Size)))
        return -14;
    switch (Name)
    {
        case 3:
            Value = Socket->Type;
            break;
        case 4:
            Value = 0;
            break;
        case 7:
            Value = Socket->WriteLimit;
            break;
        case 8:
            Value = Socket->ReadLimit;
            break;
        case 16:
            Value = Socket->PassCred;
            break;
        case 17:
            Source = &Socket->PeerCred;
            Bytes = sizeof(Socket->PeerCred);
            break;
        case 30:
            Value = Socket->Listening;
            break;
        case 38:
            Value = Socket->Local.Family == LX_NETLINK && !Socket->Route ? LX_KOBJECT_UEVENT : 0;
            break;
        case 39:
            Value = Socket->Local.Family;
            break;
        default:
            return -92;
    }
    Size = min(Size, Bytes);
    return FileCopyOut(Data, Source, Size) || FileCopyOut((PVOID)Length, &Size, sizeof(Size)) ? -14 : 0;
}

static LONG
SocketOperation(ULONG Op, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F)
{
    LX_FILE *File;
    LX_ENDPOINT *Socket;
    LX_IOVEC Io = {(PVOID)B, C};
    LX_MESSAGE Message = {0};
    LONG Result = -22;

    if (Op == 1 || Op == 8)
    {
        if (Op == 8 && !D)
            return -14;
        return CreateSocket(A, B, C, Op == 8 ? (PLONG)D : NULL);
    }
    File = LxLookup(A);
    if (!File)
        return -9;
    if (File->Type != LxSocket)
    {
        LxRelease(File);
        return -88;
    }
    if (Op == 16 || Op == 17)
    {
        if (!FileCopyIn(&Message, (PVOID)B, sizeof(Message)))
            Result = -14;
        else
        {
            Result = MessageIo(File, &Message, C, Op == 16);
            if (Op == 17 && Result >= 0 && FileCopyOut((PVOID)B, &Message, sizeof(Message)))
                Result = -14;
        }
    }
    else if (Op >= 9 && Op <= 12)
    {
        Message.Io = &Io;
        Message.Count = 1;
        if (Op >= 11)
            Message.Name = (PVOID)E;
        if (Op == 11)
            Message.NameLength = F;
        if (Op == 12 && E && !FileCopyIn(&Message.NameLength, (PVOID)F, sizeof(ULONG)))
            Result = -14;
        else
        {
            Result = MessageIo(File, &Message, D, Op == 9 || Op == 11);
            if (Op == 12 && E && Result >= 0 && FileCopyOut((PVOID)F, &Message.NameLength, sizeof(ULONG)))
                Result = -14;
        }
    }
    else if (!File->Socket)
        Result = LxInetOperation(File, Op, B, C, D, E);
    else
    {
        LxIpcLock();
        Socket = Endpoint(File->Socket, File->Id);
        if (!Socket)
            Result = -9;
        else if (Socket->Local.Family == LX_NETLINK && Op == 2)
            Result = BindMonitor(Socket, (PVOID)B, C);
        else if (Socket->Local.Family == LX_NETLINK && Op != 6 && Op != 14 && Op != 15)
            Result = -95;
        else
            switch (Op)
            {
                case 2:
                case 3:
                    Result = BindConnect(File, Socket, (PVOID)B, C, Op == 2);
                    break;
                case 4:
                    if (Socket->Type == LX_DGRAM)
                        Result = -95;
                    else if (Socket->Bound && !Socket->Peer)
                    {
                        SocketCredentials(Socket);
                        Socket->Listening = TRUE;
                        Socket->Backlog = max(1, min((ULONG)B, 4096));
                        Socket->Owner = ProcessId();
                        Result = 0;
                    }
                    break;
                case 5:
                case 18:
                    Result = AcceptSocket(File, Socket, (PVOID)B, (PULONG)C, Op == 18 ? D : 0);
                    break;
                case 6:
                case 7:
                    Result = Op == 7 && !Socket->Peer
                                 ? -107
                                 : ReturnAddress(Op == 7 ? &Socket->Remote : &Socket->Local, (PVOID)B, (PULONG)C);
                    break;
                case 13:
                    if (B <= 2)
                    {
                        if (B != 1)
                        {
                            Socket->ReadClosed = TRUE;
                            DiscardQueue(Socket);
                        }
                        if (B != 0)
                            Socket->WriteClosed = TRUE;
                        Socket->Sequence++;
                        LxNotify();
                        Result = 0;
                    }
                    break;
                case 14:
                case 15:
                    Result = SocketOption(Socket, Op == 14, B, C, (PVOID)D, E);
                    break;
            }
        LxIpcUnlock();
    }
    LxRelease(File);
    return Result;
}

LONG_PTR
LxSocketCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F)
{
    ULONG Op;

    /* The direct calls and the i386 multiplexer use the same argument order. */
    switch (Number)
    {
#ifdef _M_IX86
        case 102:
        {
            static const UCHAR Counts[] = {0, 3, 3, 3, 2, 3, 3, 3, 4, 4, 4, 6, 6, 2, 5, 5, 3, 3, 4};
            ULONG Args[6] = {0};
            if (!A || A >= RTL_NUMBER_OF(Counts))
                return -22;
            if (!FileCopyIn(Args, (PVOID)B, Counts[A] * sizeof(ULONG)))
                return -14;
            return SocketOperation(A, Args[0], Args[1], Args[2], Args[3], Args[4], Args[5]);
        }
#else
        case LX_NR(0, 43, 202, 1194):
            Op = 5;
            break;
#endif
#ifdef _M_IA64
        case 1198:
            Op = 9;
            break;
        case 1200:
            Op = 10;
            break;
#endif
        case LX_NR(359, 41, 198, 1190):
            Op = 1;
            break;
        case LX_NR(361, 49, 200, 1191):
            Op = 2;
            break;
        case LX_NR(362, 42, 203, 1192):
            Op = 3;
            break;
        case LX_NR(363, 50, 201, 1193):
            Op = 4;
            break;
        case LX_NR(367, 51, 204, 1195):
            Op = 6;
            break;
        case LX_NR(368, 52, 205, 1196):
            Op = 7;
            break;
        case LX_NR(360, 53, 199, 1197):
            Op = 8;
            break;
        case LX_NR(369, 44, 206, 1199):
            Op = 11;
            break;
        case LX_NR(371, 45, 207, 1201):
            Op = 12;
            break;
        case LX_NR(373, 48, 210, 1202):
            Op = 13;
            break;
        case LX_NR(366, 54, 208, 1203):
            Op = 14;
            break;
        case LX_NR(365, 55, 209, 1204):
            Op = 15;
            break;
        case LX_NR(370, 46, 211, 1205):
            Op = 16;
            break;
        case LX_NR(372, 47, 212, 1206):
            Op = 17;
            break;
        case LX_NR(364, 288, 242, 1334):
            Op = 18;
            break;
        default:
            return -38;
    }
    return SocketOperation(Op, A, B, C, D, E, F);
}
