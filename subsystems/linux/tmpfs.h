/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Logon session temporary files
 */

#pragma once

#define LX_TMP_FILES 64
#define LX_TMP_LIMIT (16UL * 1024 * 1024)
#define LX_TMP_FILE(File) (((File)->Type == LxMemfd || (File)->Type == LxDirectory) && (File)->Socket)
#define LX_FILE_NODE(File) (&LxTmp->Nodes[(File)->Socket])

typedef struct
{
    ULONGLONG Id, Endpoint;
    LONGLONG Size;
    ULONG Mode, Uid, Gid, Opens, Slot, Mount;
    WCHAR Path[512], Target[512];
} LX_TMP_NODE;

typedef struct
{
    LX_TMP_NODE Nodes[256];
    BOOLEAN Used[LX_TMP_FILES];
} LX_TMP_FS;

extern LX_TMP_FS *LxTmp;
ULONG LxTmpMount(PCWSTR Path);
NTSTATUS LxTmpInitialize(VOID);
LONG LxTmpOpen(PWSTR Path, ULONG Flags, ULONG Mode, LX_FILE *Source);
VOID LxTmpClose(LX_FILE *File);
LONG LxTmpStat(PCWSTR Path, LX_FILE *File, LX_STATX *Info);
LONG LxTmpAttributes(PCWSTR Path, LX_FILE *File, ULONG Mode, ULONG Uid, ULONG Gid);
LONG LxTmpPath(PCWSTR Path, BOOLEAN Create, BOOLEAN Remove, BOOLEAN Directory, ULONG Mode);
LONG LxTmpSymlink(PCWSTR Path, PCWSTR Target);
LONG LxTmpReadLink(PCWSTR Path, PWSTR *Target);
LONG LxTmpRename(PCWSTR From, PCWSTR To, BOOLEAN Exclusive);
NTSTATUS LxTmpEntry(LX_FILE *File, PWSTR Name, PULONG Type, PULONGLONG Id);
LONG LxSocketPath(PCSTR User, PUNICODE_STRING Name, BOOLEAN Bind, PULONGLONG Marker, ULONGLONG Id);
LONG LxTmpSocket(PCWSTR Path, BOOLEAN Bind, PULONGLONG Id);
NTSTATUS LxDescription(ULONGLONG Id, PHANDLE Handle, BOOLEAN Create);
BOOLEAN LxMemMapped(ULONGLONG Id);
#define LX_FILE_SIZE(File) (*(LX_TMP_FILE(File) ? &LX_FILE_NODE(File)->Size : &LX_MEM_STATE(File)->Size))
