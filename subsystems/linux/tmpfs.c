/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Volatile files and socket names shared by Linux processes
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "tmpfs.h"

#define LX_S_IFSOCK 0140000
#define DIRECTORY(Node) (((Node)->Mode & 0170000) == LX_S_IFDIR)
#define COUNT RTL_NUMBER_OF

LX_TMP_FS *LxTmp;
static HANDLE Sections[LX_TMP_FILES];
static PCWSTR const Mounts[] = {L"/tmp", L"/run/user", L"/dev/shm"};

ULONG
LxTmpMount(PCWSTR Path)
{
    ULONG i, Length;
    if (Path)
        for (i = 0; i < COUNT(Mounts); ++i)
        {
            Length = wcslen(Mounts[i]);
            if (!wcsncmp(Path, Mounts[i], Length) && (!Path[Length] || Path[Length] == '/'))
                return i + 6;
        }
    return 0;
}

static LX_TMP_NODE *
Lookup(PCWSTR Path)
{
    ULONG i;
    for (i = 1; i < COUNT(LxTmp->Nodes); ++i)
        if (LxTmp->Nodes[i].Path[0] && !wcscmp(LxTmp->Nodes[i].Path, Path))
            return &LxTmp->Nodes[i];
    return NULL;
}

static LONG
Parent(PCWSTR Path)
{
    WCHAR Name[COUNT(LxTmp->Nodes[0].Path)];
    PWSTR Last;
    LX_TMP_NODE *Node;

    if (wcslen(Path) >= COUNT(Name))
        return -36;
    wcscpy(Name, Path);
    Last = wcsrchr(Name, '/');
    if (wcslen(Last + 1) > 255)
        return -36;
    *Last = 0;
    Node = Lookup(Name);
    return !Node ? -2 : DIRECTORY(Node) ? 0 : -20;
}

static BOOLEAN
Child(PCWSTR Path, PCWSTR Prefix)
{
    SIZE_T Length = wcslen(Prefix);
    return !wcsncmp(Path, Prefix, Length) && Path[Length] == '/';
}

static LONG
Empty(LX_TMP_NODE *Node)
{
    ULONG i;
    if (!wcscmp(Node->Path, Mounts[Node->Mount - 6]))
        return -16;
    if (DIRECTORY(Node))
        for (i = 1; i < COUNT(LxTmp->Nodes); ++i)
            if (Child(LxTmp->Nodes[i].Path, Node->Path))
                return -39;
    return 0;
}

static VOID
Reclaim(LX_TMP_NODE *Node)
{
    if (Node->Path[0] || Node->Opens || !Node->Id)
        return;
    if (Node->Slot)
    {
        if (LxMemMapped(Node->Id))
            return;
        if (Node->Size)
        {
            PVOID View = NULL;
            SIZE_T Size = Node->Size;
            if (!NT_SUCCESS(NtMapViewOfSection(Sections[Node->Slot - 1], NtCurrentProcess(), &View,
                                               0, 0, NULL, &Size, ViewUnmap, 0, PAGE_READWRITE)))
                return;
            RtlZeroMemory(View, Size);
            NtUnmapViewOfSection(NtCurrentProcess(), View);
        }
        LxTmp->Used[Node->Slot - 1] = FALSE;
    }
    RtlZeroMemory(Node, sizeof(*Node));
}

static LONG
Create(PCWSTR Path, ULONG Mode, LX_TMP_NODE **Result)
{
    ULONG i, Slot = 0;
    LX_TMP_NODE *Node = NULL;
    LUID Id;
    LONG Error;

    if (Lookup(Path))
        return -17;
    if (wcscmp(Path, Mounts[LxTmpMount(Path) - 6]))
    {
        Error = Parent(Path);
        if (Error)
            return Error;
    }
    for (i = 1; i < COUNT(LxTmp->Nodes); ++i)
    {
        LX_TMP_NODE *Entry = &LxTmp->Nodes[i];
        Reclaim(Entry);
        if (!Entry->Id && !Node)
            Node = Entry;
    }
    if (!Node)
        return -28;
    if ((Mode & 0170000) == LX_S_IFREG)
    {
        for (i = 0; i < COUNT(Sections) && LxTmp->Used[i]; ++i)
            ;
        if (i == COUNT(Sections))
            return -28;
        LxTmp->Used[i] = TRUE;
        Slot = i + 1;
    }
    NtAllocateLocallyUniqueId(&Id);
    Node->Id = ((ULONGLONG)(ULONG)Id.HighPart << 32) | Id.LowPart;
    Node->Slot = Slot;
    Node->Uid = LxUserId;
    Node->Gid = LxGroupId;
    Node->Mode = Mode;
    Node->Mount = LxTmpMount(Path);
    wcscpy(Node->Path, Path);
    if (Result)
        *Result = Node;
    LxFileEvent(Path, LX_IN_CREATE, DIRECTORY(Node), NULL);
    return 0;
}

/* Each process holds the session's sparse pagefile sections. A linked
 * file survives the last close without a permanent NT object or a disk. */
NTSTATUS
LxTmpInitialize(VOID)
{
    WCHAR Buffer[96];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Limit;
    NTSTATUS Status;
    ULONG i;

    Limit.QuadPart = LX_TMP_LIMIT;
    for (i = 0; i < COUNT(Sections); ++i)
    {
        _snwprintf(Buffer, COUNT(Buffer), L"\\RPC Control\\LxTmp-%lu-%08lx%08lx-%lu",
                   NtCurrentPeb()->SessionId, LxLogon.HighPart, LxLogon.LowPart, i);
        RtlInitUnicodeString(&Name, Buffer);
        InitializeObjectAttributes(&Attributes, &Name, OBJ_INHERIT, NULL, NULL);
        Status = NtOpenSection(&Sections[i], SECTION_ALL_ACCESS, &Attributes);
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
            Status = NtCreateSection(&Sections[i], SECTION_ALL_ACCESS, &Attributes, &Limit,
                                     PAGE_READWRITE, SEC_COMMIT, NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    for (i = 0; i < COUNT(Mounts); ++i)
        Create(Mounts[i], LX_S_IFDIR | (i == 1 ? 0755 : 01777), NULL);
    Create(L"/tmp/home", LX_S_IFDIR | 0755, NULL);
    _snwprintf(Buffer, COUNT(Buffer), L"/tmp/home/%lu", LxUserId);
    Create(Buffer, LX_S_IFDIR | 0700, NULL);
    wcscat(Buffer, L"/.cache");
    Create(Buffer, LX_S_IFDIR | 0700, NULL);
    _snwprintf(Buffer, COUNT(Buffer), L"/run/user/%lu", LxUserId);
    Create(Buffer, LX_S_IFDIR | 0700, NULL);
    return STATUS_SUCCESS;
}

LONG
LxTmpSymlink(PCWSTR Path, PCWSTR Target)
{
    LX_TMP_NODE *Node;
    LONG Result;
    ULONG Bytes;

    if (!*Target)
        return -2;
    if (wcslen(Target) >= COUNT(Node->Target))
        return -36;
    if (!NT_SUCCESS(RtlUnicodeToUTF8N(NULL, 0, &Bytes, Target, wcslen(Target) * sizeof(WCHAR))))
        return -84;
    LxIpcLock();
    Result = Create(Path, 0120777, &Node);
    if (!Result)
    {
        wcscpy(Node->Target, Target);
        Node->Size = Bytes;
    }
    LxIpcUnlock();
    return Result;
}

LONG
LxTmpReadLink(PCWSTR Path, PWSTR *Target)
{
    LX_TMP_NODE *Node;
    LONG Result = 0;
    LxIpcLock();
    Node = Lookup(Path);
    if (!Node)
        Result = -2;
    else if (!Node->Target[0])
        Result = -22;
    else if (Target)
    {
        *Target = RtlAllocateHeap(RtlGetProcessHeap(), 0, (wcslen(Node->Target) + 1) * sizeof(WCHAR));
        if (*Target)
            wcscpy(*Target, Node->Target);
        else
            Result = -12;
    }
    LxIpcUnlock();
    return Result;
}

LONG
LxTmpOpen(PWSTR Path, ULONG Flags, ULONG Mode, LX_FILE *Source)
{
    LX_FILE *File = NULL;
    LX_TMP_NODE *Node;
    LONG Error = 0;
    NTSTATUS Status;
    HANDLE Section;

    LxIpcLock();
    Node = Source ? LX_FILE_NODE(Source) : Lookup(Path);
    if (!Node && (Flags & LX_O_DIRECTORY) && (Flags & LX_O_CREAT))
        Error = -22;
    else if (!Node)
        Error = Flags & LX_O_CREAT ? Create(Path, LX_S_IFREG | (Mode & 07777), &Node) : -2;
    else if ((Flags & LX_O_CREAT) && (Flags & LX_O_EXCL))
        Error = -17;
    if (!Error)
    {
        if ((Flags & LX_O_DIRECTORY) && !DIRECTORY(Node))
            Error = -20;
        else if (DIRECTORY(Node) && (Flags & (LX_O_ACCMODE | LX_O_CREAT | LX_O_TRUNC)))
            Error = -21;
        else if (!DIRECTORY(Node) && !Node->Slot)
            Error = -6;
    }
    if (!Error)
    {
        File = LxNewFile(NULL, Flags, DIRECTORY(Node) ? LxDirectory : LxMemfd, Path);
        if (!File)
            Error = -12;
    }
    if (File)
    {
        File->Socket = Node - LxTmp->Nodes;
        ++Node->Opens;
        Status = LxDescription(File->Id, &Section, TRUE);
        if (NT_SUCCESS(Status))
            Status = LxAttachState(File, Section);
        if (NT_SUCCESS(Status) && Node->Slot)
        {
            File->State->Flags = File->Flags;
            File->State->Seals = LX_SEAL_SEAL;
            Status = NtDuplicateObject(NtCurrentProcess(), Sections[Node->Slot - 1], NtCurrentProcess(),
                                       &File->Handle, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
        }
        Error = LxError(Status);
        if (!Error && (Flags & LX_O_TRUNC))
            Error = LxMemTruncate(File, 0);
        if (!Error && !(Flags & LX_O_PATH))
            LxFileEvent(Path, LX_IN_OPEN, DIRECTORY(Node), NULL);
    }
    LxIpcUnlock();
    if (!File)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Path);
    if (Error)
    {
        LxRelease(File);
        return Error;
    }
    return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

VOID
LxTmpClose(LX_FILE *File)
{
    LX_TMP_NODE *Node = LX_FILE_NODE(File);
    OBJECT_BASIC_INFORMATION Info;

    LxIpcLock();
    if (!File->Shared || (NT_SUCCESS(NtQueryObject(File->Shared, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
                          Info.HandleCount == 1))
    {
        --Node->Opens;
        Reclaim(Node);
    }
    /* Serialize the last handle test with closes in other processes. */
    if (File->Shared)
    {
        NtClose(File->Shared);
        File->Shared = NULL;
        if (LxSessionFiles->Locks || LxSessionFiles->Records)
            LxNotify();
    }
    LxIpcUnlock();
}

LONG
LxTmpStat(PCWSTR Path, LX_FILE *File, LX_STATX *Info)
{
    LX_TMP_NODE *Node;
    LxIpcLock();
    Node = File ? LX_FILE_NODE(File) : Lookup(Path);
    if (Node)
    {
        Info->Mask = 0x7ff;
        Info->BlockSize = PAGE_SIZE;
        Info->Mode = Node->Mode;
        Info->Inode = Node->Id;
        Info->Uid = Node->Uid;
        Info->Gid = Node->Gid;
        Info->Links = Node->Path[0] ? (DIRECTORY(Node) ? 2 : 1) : 0;
        Info->Minor = Info->MountId = Node->Mount;
        Info->Size = Node->Size;
        Info->Blocks = (Node->Size + 511) / 512;
    }
    LxIpcUnlock();
    return Node ? 0 : -2;
}

LONG
LxTmpAttributes(PCWSTR Path, LX_FILE *File, ULONG Mode, ULONG Uid, ULONG Gid)
{
    LX_TMP_NODE *Node;
    if ((Uid != MAXULONG && Uid != LxUserId) || (Gid != MAXULONG && Gid != LxGroupId))
        return -1;
    LxIpcLock();
    Node = File ? LX_FILE_NODE(File) : Lookup(Path);
    if (Node)
    {
        if (Mode != MAXULONG)
            Node->Mode = (Node->Mode & 0170000) | (Mode & 07777);
        if (Uid != MAXULONG)
            Node->Uid = Uid;
        if (Gid != MAXULONG)
            Node->Gid = Gid;
        LxFileEvent(Node->Path, LX_IN_ATTRIB, DIRECTORY(Node), NULL);
    }
    LxIpcUnlock();
    return Node ? 0 : -2;
}

LONG
LxTmpPath(PCWSTR Path, BOOLEAN Make, BOOLEAN Remove, BOOLEAN Directory, ULONG Mode)
{
    LONG Result = 0;
    LX_TMP_NODE *Node;
    LxIpcLock();
    Node = Lookup(Path);
    if (Make)
        Result = Create(Path, LX_S_IFDIR | (Mode & 07777), NULL);
    else if (!Node)
        Result = -2;
    else if (Directory && !DIRECTORY(Node))
        Result = -20;
    else if (Remove)
    {
        Result = !Directory && DIRECTORY(Node) ? -21 : Empty(Node);
        if (!Result)
        {
            LxFileEvent(Path, LX_IN_DELETE, Directory, NULL);
            Node->Path[0] = 0;
            Reclaim(Node);
        }
    }
    LxIpcUnlock();
    return Result;
}

LONG
LxTmpRename(PCWSTR From, PCWSTR To, BOOLEAN Exclusive)
{
    LX_TMP_NODE *Source, *Target, *Node;
    ULONG i, Length = wcslen(From), New = wcslen(To);
    LONG Result;

    if (LxTmpMount(From) != LxTmpMount(To))
        return -18;
    LxIpcLock();
    Source = Lookup(From);
    Target = Lookup(To);
    Result = !Source ? -2 : Target && Exclusive ? -17 : Parent(To);
    if (!Result && Source != Target)
    {
        if (!wcscmp(From, Mounts[Source->Mount - 6]))
            Result = -16;
        else if (Child(To, From))
            Result = -22;
        else if (Target && DIRECTORY(Target) != DIRECTORY(Source))
            Result = DIRECTORY(Target) ? -21 : -20;
        else if (Target)
            Result = Empty(Target);
        for (i = 1; !Result && i < COUNT(LxTmp->Nodes); ++i)
        {
            Node = &LxTmp->Nodes[i];
            if (Child(Node->Path, From) && wcslen(Node->Path) - Length + New >= COUNT(Node->Path))
                Result = -36;
        }
        if (!Result)
        {
            if (Target)
            {
                Target->Path[0] = 0;
                Reclaim(Target);
            }
            for (i = 1; i < COUNT(LxTmp->Nodes); ++i)
            {
                Node = &LxTmp->Nodes[i];
                if (Node != Source && !Child(Node->Path, From))
                    continue;
                memmove(Node->Path + New, Node->Path + Length, (wcslen(Node->Path) - Length + 1) * sizeof(WCHAR));
                memcpy(Node->Path, To, New * sizeof(WCHAR));
            }
            LxFileEvent(From, LX_IN_MOVE_FROM, DIRECTORY(Source), To);
        }
    }
    LxIpcUnlock();
    return Result;
}

NTSTATUS
LxTmpEntry(LX_FILE *File, PWSTR Name, PULONG Type, PULONGLONG Id)
{
    LX_TMP_NODE *ParentNode = LX_FILE_NODE(File);
    ULONG i, Index = File->Position;
    NTSTATUS Status = STATUS_NO_MORE_FILES;

    LxIpcLock();
    if (Index < 2)
    {
        wcscpy(Name, Index ? L".." : L".");
        *Type = 4;
        *Id = ParentNode->Id;
        Status = STATUS_SUCCESS;
    }
    else if (*ParentNode->Path)
    {
        Index -= 2;
        for (i = 1; i < COUNT(LxTmp->Nodes); ++i)
        {
            LX_TMP_NODE *Node = &LxTmp->Nodes[i];
            PCWSTR Leaf;
            if (!Child(Node->Path, ParentNode->Path))
                continue;
            Leaf = Node->Path + wcslen(ParentNode->Path) + 1;
            if (wcschr(Leaf, '/') || Index--)
                continue;
            wcscpy(Name, Leaf);
            *Type = Node->Mode >> 12;
            *Id = Node->Id;
            Status = STATUS_SUCCESS;
            break;
        }
    }
    LxIpcUnlock();
    return Status;
}

LONG
LxTmpSocket(PCWSTR Path, BOOLEAN Bind, PULONGLONG Id)
{
    LX_TMP_NODE *Node;
    LONG Error;
    if (Bind)
    {
        Error = Create(Path, LX_S_IFSOCK | 0755, &Node);
        if (Error)
            return Error == -17 ? -98 : Error;
        Node->Endpoint = *Id;
        return 0;
    }
    Node = Lookup(Path);
    if (!Node)
        return -2;
    if (!Node->Endpoint)
        return -111;
    *Id = Node->Endpoint;
    return 0;
}
