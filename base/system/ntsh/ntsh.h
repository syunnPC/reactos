/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Shell interfaces
 */

#ifndef _NTSH_H_
#define _NTSH_H_

#include <stdio.h>
#include <stdlib.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>

#define NTOS_MODE_USER
#include <ndk/cmfuncs.h>
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/setypes.h>
#include <reactos/libs/ntcon.h>

typedef struct _COMMAND
{
    ULONG Count;
    PWSTR *Args;
    PWSTR Input, Output, Error;
    BOOLEAN Append, AppendError, MergeError;
    HANDLE Process;
    struct _COMMAND *Next;
} COMMAND, *PCOMMAND;

typedef struct _STREAMS
{
    HANDLE Input, Output, Error;
} STREAMS, *PSTREAMS;

typedef NTSTATUS (*BUILTIN)(PSTREAMS Io, ULONG Count, PWSTR *Args);

typedef struct _ENTRY
{
    PCWSTR Name;
    BUILTIN Function;
    PCWSTR Usage;
} ENTRY;

extern const ENTRY Commands[];
extern BOOLEAN Exiting;
extern NTSTATUS ExitCode;
extern ULONG LastPid;

#define Equal(a, b) (_wcsicmp((a), (b)) == 0)

static __inline PVOID
Alloc(SIZE_T Bytes)
{
    return RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Bytes);
}

static __inline PVOID
Grow(PVOID Buffer, SIZE_T Bytes)
{
    if (!Buffer)
        return Alloc(Bytes);
    return RtlReAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Buffer, Bytes);
}

static __inline VOID
Free(PVOID Buffer)
{
    if (Buffer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
}

PWSTR
Join(
    PCWSTR Left,
    PCWSTR Separator,
    PCWSTR Right);

PWSTR
CombinePath(
    PCWSTR Directory,
    PCWSTR Name);

NTSTATUS
Number(
    PCWSTR Text,
    PULONG Value);

NTSTATUS
ParseLine(
    PCWSTR Line,
    PCOMMAND *Result);

WCHAR
DriveLetter(
    PCWSTR Path);

NTSTATUS
ReadArgument(
    PCWSTR *Line,
    BOOLEAN Shell,
    PWSTR *Result);

VOID
FreeCommands(
    PCOMMAND Command);

PWSTR *
ParseProgram(PWSTR *Args, PULONG Flags);
PWSTR
BuildCommandLine(
    PWSTR *Args);

NTSTATUS
ReadBytes(
    HANDLE File,
    PVOID Buffer,
    ULONG Length,
    PULONG Read);

NTSTATUS
WriteBytes(
    HANDLE File,
    PVOID Buffer,
    ULONG Length);

NTSTATUS
WriteText(
    HANDLE File,
    PCWSTR Text,
    ULONG Length);

NTSTATUS
Print(
    HANDLE File,
    PCWSTR Format,
    ...);

NTSTATUS
ReadLine(
    PWSTR *Line);

VOID
FreeHistory(VOID);

NTSTATUS
RunScript(
    PSTREAMS Io,
    HANDLE File,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
RunLine(
    PSTREAMS Io,
    PCWSTR Line,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
ReadText(
    PSTREAMS Io,
    HANDLE File);

NTSTATUS
Dispatch(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
Execute(
    PSTREAMS Io,
    PCOMMAND Commands);

NTSTATUS
Launch(
    PSTREAMS Io,
    PWSTR *Args,
    PHANDLE Process);

NTSTATUS
WaitProcess(
    HANDLE Process);

VOID
CloseJobs(VOID);

NTSTATUS
ProcessCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
NativePath(
    PCWSTR Path,
    PUNICODE_STRING Name);

NTSTATUS
OpenSource(
    PHANDLE Input,
    PCWSTR Source);

NTSTATUS
OpenFilePath(
    PHANDLE File,
    PCWSTR Path,
    ACCESS_MASK Access,
    ULONG Action,
    ULONG Options);

typedef NTSTATUS (*DIRECTORY_CALLBACK)(PFILE_DIRECTORY_INFORMATION Info, PVOID Context);
NTSTATUS
EnumerateFiles(
    PCWSTR Path,
    PCWSTR Mask,
    DIRECTORY_CALLBACK Callback,
    PVOID Context);

NTSTATUS
FileCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
VolumeCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
SystemCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
MoreCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
PnpCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

NTSTATUS
OpenRegistryKey(
    PHANDLE Key,
    PCWSTR Path,
    ACCESS_MASK Access,
    BOOLEAN Create);

NTSTATUS
RegistryCommand(
    PSTREAMS Io,
    ULONG Count,
    PWSTR *Args);

#endif
