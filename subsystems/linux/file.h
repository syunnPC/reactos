/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Shared interfaces for Linux file descriptions and wait sets
 */

#pragma once

#define LX_SEAL_SEAL 1

NTSTATUS NTAPI
RtlUnicodeToUTF8N(PCHAR Destination, ULONG Capacity, PULONG Written, PCWSTR Source, ULONG Length);

typedef enum
{
    LxRegular,
    LxDirectory,
    LxPipe,
    LxTerminal,
    LxNull,
    LxZero,
    LxRandom,
    LxUrandom,
    LxSocket,
    LxEvent,
    LxTimer,
    LxMemfd,
    LxSignal,
    LxInotify,
    LxEpoll,
    LxPtyMaster,
    LxPtySlave,
    LxFull,
    LxVirtualFile,
    LxEvdev,
    LxDrmCard,
    LxSurface
} LX_TYPE;

typedef struct _LX_DIRECTORY_ENTRY LX_DIRECTORY_ENTRY;
typedef struct _LX_STATE
{
    ULONG Flags, Sequence;
    ULONG Seals, Clock;
    union
    {
        ULONGLONG Counter;
        ULONGLONG InodeId;
    };
    LONGLONG Due, Interval;
    LONGLONG Size, Offset;
    BOOLEAN Semaphore, Relative, DmaBuf, Revoked, NoExec;
} LX_STATE;

/* dup shares the open file description. Only FD_CLOEXEC belongs to a slot. */
typedef struct
{
    HANDLE Handle;
    HANDLE Shared, Backing;
    LX_STATE *State, *Inode;
    ULONGLONG Id;
    ULONG Socket;
    ULONG Sequence;
    LONG References;
    ULONG First;
    ULONG Flags;
    LX_TYPE Type;
    DEVICE_TYPE Device;
    RTL_CRITICAL_SECTION Lock;
    PWSTR Path;
    struct _LX_DRM_OBJECT *Objects;
    struct _LX_SURFACE *Surface;
    LX_DIRECTORY_ENTRY *Entry;
    ULONGLONG Position;
    BOOLEAN Pending, BasicEntries;
} LX_FILE;

LX_FILE *
LxNewFile(HANDLE Handle, ULONG Flags, LX_TYPE Type, PWSTR Path);

LX_FILE *
LxLookup(ULONG Fd);

VOID
LxRelease(LX_FILE *File);

LONG
LxInstall(LX_FILE *File, ULONG Fd, BOOLEAN Exact, BOOLEAN CloseOnExec);

LONG
LxClose(ULONG Fd);

LONGLONG
LxMonotonicTime(VOID);

BOOLEAN
FileCopyIn(PVOID Destination, const VOID *Source, SIZE_T Size);

LONG
FileCopyOut(PVOID Destination, const VOID *Source, SIZE_T Size);

LONG
LxReadTimeout(PVOID Buffer, BOOLEAN Wide, BOOLEAN Nano, PLONGLONG Timeout);

#define LX_FD_FLAGS (LX_O_NONBLOCK | LX_O_CLOEXEC)
#define LX_POLLRDHUP 0x2000
#define LX_MEM_LIMIT (256UL * 1024 * 1024)

typedef struct
{
    HANDLE Handles[MAXIMUM_WAIT_OBJECTS];
    LONGLONG Due[2];
    ULONG TimerIndex[2];
    ULONG Count;
    BOOLEAN Rescan;
    ULONG Depth;
} LX_WAIT_SET;

#define LX_MEM_STATE(File) ((File)->Inode ? (File)->Inode : (File)->State)
#define LX_MEM_ID(File) ((File)->Inode ? (File)->Inode->InodeId : (File)->Id)
NTSTATUS LxEnsureMemfd(LX_FILE *File);
LONG LxReopenMemfd(LX_FILE *Source, ULONG Flags);
LONG LxDmaBuffer(LX_FILE *Source, ULONG Bytes, ULONG Flags, LX_FILE **Result);
NTSTATUS LxCreateState(LX_FILE *File, ULONG Extra);
NTSTATUS LxInitializeIpc(VOID);
VOID LxIpcLock(VOID);
VOID LxIpcUnlock(VOID);
VOID LxNotify(VOID);
HANDLE LxWatchChanges(VOID);
NTSTATUS
LxAttachState(LX_FILE *File, HANDLE Section);
LONG
LxNewIpcFile(LX_TYPE Type, ULONG Flags, ULONG Extra, LX_FILE **Result);
LONG
LxIpcIo(LX_FILE *File, LX_IOVEC *Vector, ULONG Count, BOOLEAN Write, BOOLEAN Positioned, LONGLONG Offset);
NTSTATUS
LxMemMapping(LX_FILE *File, PHANDLE Writer, BOOLEAN Writable);
LONG
LxSeals(LX_FILE *File, ULONG Command, ULONG Value);
LONG
LxMemTruncate(LX_FILE *File, LONGLONG Size);
LONG_PTR
LxMemSeek(LX_FILE *File, LONGLONG Offset, ULONG Whence, PLONGLONG Result);
LONG LxSignalFd(LONG Fd, PVOID User, SIZE_T Size, ULONG Flags);
LONG LxSignalRead(LX_FILE *File, LX_IOVEC *Vector, ULONG Count);
LONG LxSignalEvents(LX_FILE *File, PULONG Sequence);
LONG LxEpollEvents(LX_FILE *File, LX_WAIT_SET *Set, PULONG Sequence);
LONG
LxIpcEvents(LX_FILE *File, PULONG Sequence, LX_WAIT_SET *Set);
LONG
LxSocketEvents(LX_FILE *File, PULONG Available, PULONG Sequence, LX_WAIT_SET *Set);
VOID
LxForkSocket(LX_FILE *File, ULONG Pid);
VOID
LxCloseSocket(LX_FILE *File);
LONG
LxSocketIo(LX_FILE *File, LX_IOVEC *Vector, ULONG Count, BOOLEAN Write);
LONG_PTR
LxIpcSystemCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F);
LONG_PTR
LxSocketCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F);
LONG_PTR
LxEpollCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F);
SHORT
LxReadyEvents(LONG Fd, SHORT Events, LX_WAIT_SET *Set, ULONGLONG Id, PULONG Sequence);
VOID
LxAddWait(LX_WAIT_SET *Set, HANDLE Handle);
LONG
LxWaitSet(LX_WAIT_SET *Set, LONGLONG Remaining);
VOID
LxBeginWait(LX_WAIT_SET *Set, BOOLEAN Wait);

typedef struct
{
    ULONGLONG Parent, Child;
} LX_EDGE;

typedef struct
{
    ULONGLONG Inode;
    ULONG Volume;
} LX_FILE_KEY;

typedef struct
{
    LX_FILE_KEY Key;
    LONGLONG Created;
    ULONG Mode, Uid, Gid;
} LX_FILE_MODE;

typedef struct
{
    LX_FILE_KEY Key;
    ULONGLONG Owner;
    BOOLEAN Exclusive;
} LX_FILE_LOCK;

typedef struct
{
    LX_FILE_KEY Key;
    ULONGLONG Description;
    LONGLONG Start, End;
    LONG Pid;
    SHORT Type;
} LX_RECORD;

VOID LxUnlockProcess(ULONG Pid, LX_FILE_KEY *Key);

#define LX_VT_COUNT 63

typedef struct
{
    UCHAR Process, Wait;
    SHORT Release, Acquire, Force;
} LX_VT_MODE;

typedef struct
{
    LX_VT_MODE Mode;
    ULONG Owner, Opens, Graphics, Keyboard, Meta;
} LX_VT;

LONG LxVtNumber(PCWSTR Path);
LONG LxVtOpen(LX_FILE *File, ULONG Index);
VOID LxVtClose(LX_FILE *File);
LONG LxVtControl(LX_FILE *File, ULONG Code, PVOID Data);

#define LX_IN_ACCESS    0x001
#define LX_IN_MODIFY    0x002
#define LX_IN_ATTRIB    0x004
#define LX_IN_CLOSE_WR  0x008
#define LX_IN_CLOSE_RD  0x010
#define LX_IN_OPEN      0x020
#define LX_IN_MOVE_FROM 0x040
#define LX_IN_MOVE_TO   0x080
#define LX_IN_CREATE    0x100
#define LX_IN_DELETE    0x200
#define LX_IN_DELETE_SELF 0x400
#define LX_IN_MOVE_SELF   0x800

typedef struct
{
    ULONG Queue, Mask;
    LONG Id;
    WCHAR Path[1024];
} LX_WATCH;

typedef struct
{
    ULONG Next, Sequence, Last, Length;
    BOOLEAN Used, Overflow;
    UCHAR Data[16384];
} LX_NOTIFY_QUEUE;

LONG LxInotifyInit(ULONG Flags);
VOID LxInotifyClose(LX_FILE *File);
LONG LxInotifyWatch(LX_FILE *File, PCWSTR Path, ULONG Mask, LONG Id);
VOID LxFileEvent(PCWSTR Path, ULONG Mask, BOOLEAN Directory, PCWSTR Destination);
ULONG LxInotifyBytes(LX_FILE *File, PULONG Sequence);
LONG LxInotifyRead(LX_FILE *File, LX_IOVEC *Vector, ULONG Count);

typedef struct
{
    ULONG Watches, Cookie;
    LX_WATCH Watch[256];
    LX_NOTIFY_QUEUE Queues[32];
    ULONG Active, Pending;
    LX_VT Console[LX_VT_COUNT];
    ULONG Edges, Locks, Modes, Records;
    LX_RECORD Record[4096];
    LX_EDGE Graph[4096];
    LX_FILE_LOCK Lock[4096];
    LX_FILE_MODE Mode[8192];
} LX_SESSION_FILES;

extern LX_SESSION_FILES *LxSessionFiles;
VOID LxCloseEpoll(LX_FILE *File);

extern LUID LxLogon;
#define LX_PTY_COUNT 256
#define LX_PTY(File) ((File)->Type == LxPtyMaster || (File)->Type == LxPtySlave)
BOOLEAN LxPtyExists(ULONG Index);
LONG LxPtyOpen(LX_FILE *File);
LONG LxPtyControl(LX_FILE *File, ULONG Code, PVOID Data);
LONG LxPtyTransfer(LX_FILE *File, PUCHAR Buffer, ULONG Count, BOOLEAN Write);
SHORT LxPtyEvents(LX_FILE *File, PULONG Sequence);
VOID LxPtyClose(LX_FILE *File);
ULONG LxVirtualFs(PCWSTR Path);
LX_TYPE LxVirtualType(PCWSTR Path);
NTSTATUS LxVirtualEntry(LX_FILE *File, PWSTR Name, PULONG Type);
LONG LxVirtualRead(LX_FILE *File, PVOID Buffer, ULONG Count, PLARGE_INTEGER Offset);
VOID LxInitializeApps(PCWSTR Root);
PCWSTR LxApplicationRoot(PCWSTR Path);
VOID LxVirtualArgs(PULONG_PTR Args);
ULONG LxDescriptorCount(VOID);
LONG LxExecPath(LONG Dir, PCSTR User, ULONG Flags, PCHAR Buffer, ULONG Size);
