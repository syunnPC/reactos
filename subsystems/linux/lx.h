/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native Linux ABI services
 */

#pragma once

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>

#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/sefuncs.h>
#include <reactos/elf/reactos.h>

#if defined(_M_IA64)
#define LX_NR(i386, amd64, arm64, ia64) ia64
#define LX_LEGACY_NR(i386, amd64, ia64) ia64

static inline PULONG_PTR
LxIa64Register(ULONG_PTR Base, ULONG Index)
{
    /* Every 64th slot holds the NaT bits of the preceding 63 registers. */
    return (PULONG_PTR)Base + Index + (((Base >> 3) & 63) + Index) / 63;
}
#elif defined(_M_ARM64)
#define LX_NR(i386, amd64, arm64, ia64) arm64
#elif defined(_M_AMD64)
#define LX_NR(i386, amd64, arm64, ia64) amd64
#define LX_LEGACY_NR(i386, amd64, ia64) amd64
#define LX_X86_NR(i386, amd64) amd64
#else
#define LX_NR(i386, amd64, arm64, ia64) i386
#define LX_LEGACY_NR(i386, amd64, ia64) i386
#define LX_X86_NR(i386, amd64) i386
#endif

#define LX_CLONE_VM             0x00000100
#define LX_CLONE_FS             0x00000200
#define LX_CLONE_FILES          0x00000400
#define LX_CLONE_SIGHAND        0x00000800
#define LX_CLONE_THREAD         0x00010000
#define LX_CLONE_SYSVSEM        0x00040000
#define LX_CLONE_SETTLS         0x00080000
#define LX_CLONE_PARENT_SETTID  0x00100000
#define LX_CLONE_CHILD_CLEARTID 0x00200000
#define LX_CLONE_DETACHED       0x00400000
#define LX_CLONE_CHILD_SETTID   0x01000000

LONG_PTR
LxCloneThread(ULONG Flags, ULONG_PTR Stack, PULONG ParentTid, PULONG ChildTid, ULONG_PTR Tls, PULONG_PTR Frame);

NTSTATUS
LxAfterForkThread(PVOID Original, PULONG ClearTid);

LONG
LxSignalMask(ULONG How, PVOID Set, PVOID Previous, SIZE_T Size);

VOID
LxLockMemory(VOID);

VOID
LxUnlockMemory(BOOLEAN Child);

NTSTATUS
LxLockFiles(VOID);

VOID
LxUnlockFiles(ULONG ChildPid);

extern ULONG LxUserId, LxGroupId;


NTSTATUS
LxInitializeProcess(VOID);

ULONG
LxGetPid(VOID);

ULONG_PTR
LxTakeChildStack(VOID);

LONG_PTR
LxProcessSystemCall(
    ULONG Number,
    ULONG_PTR A,
    ULONG_PTR B,
    ULONG_PTR C,
    ULONG_PTR D,
    ULONG_PTR E,
    ULONG_PTR F,
    ULONG_PTR *Frame);

VOID
LxAfterForkFiles(VOID);

NTSTATUS
LxExportFiles(
    PRTL_USER_PROCESS_INFORMATION Child);

VOID
LxCloseFiles(VOID);

LONG_PTR
LxResolvePath(
    LONG Dir,
    PCSTR Path,
    PUNICODE_STRING NtName);

NTSTATUS
LxInitializeFiles(VOID);

NTSTATUS
LxInitializePaths(
    PULONG_PTR Argv0,
    PCHAR *ExecName);

NTSTATUS
LxReferenceFile(
    LONG Fd,
    PHANDLE Handle,
    PULONGLONG Id,
    PULONGLONG Length,
    PULONGLONG Offset,
    PHANDLE Writer,
    BOOLEAN Writable);

LONG_PTR
LxFileSystemCall(
    ULONG Number,
    ULONG_PTR A,
    ULONG_PTR B,
    ULONG_PTR C,
    ULONG_PTR D,
    ULONG_PTR E,
    ULONG_PTR F);

LONG_PTR
LxError(
    NTSTATUS Status);

LONG_PTR
LxMap(
    PVOID Address,
    SIZE_T Length,
    ULONG Prot,
    ULONG Flags,
    LONG Fd,
    ULONGLONG Offset);

LONG_PTR
LxUnmap(
    PVOID Address,
    SIZE_T Length);

LONG_PTR
LxProtect(
    PVOID Address,
    SIZE_T Length,
    ULONG Prot);

LONG_PTR
LxBreak(
    ULONG_PTR End);

LONG_PTR
LxFutex(
    PULONG Address,
    ULONG Op,
    ULONG Value,
    ULONG_PTR Arg,
    PULONG Address2,
    ULONG Value3,
    BOOLEAN Wide);

LONG_PTR
LxClock(
    ULONG Id,
    PVOID Buffer,
    BOOLEAN Wide,
    BOOLEAN Resolution);

LONG_PTR
LxGetTime(
    PVOID Buffer,
    PVOID Zone);

LONG_PTR
LxTime(
    LONG_PTR *Result);

LONG_PTR
LxSleep(
    ULONG Id,
    ULONG Flags,
    PVOID Request,
    PVOID Remain,
    BOOLEAN Wide);

static inline BOOLEAN
LxAccessible(PVOID Address, SIZE_T Size, BOOLEAN Write)
{
    MEMORY_BASIC_INFORMATION Info;
    NTSTATUS Status;
    SIZE_T Available;

    while (Size)
    {
        Status = NtQueryVirtualMemory(NtCurrentProcess(), Address, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status) || Info.State != MEM_COMMIT || (Info.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            return FALSE;
        if (Write &&
            !(Info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)))
            return FALSE;
        Available = Info.RegionSize - ((ULONG_PTR)Address - (ULONG_PTR)Info.BaseAddress);
        if (Size <= Available)
            return TRUE;
        Size -= Available;
        Address = (PUCHAR)Address + Available;
    }
    return TRUE;
}

static inline LONG
LxCopyOut(PVOID Destination, const VOID *Source, SIZE_T Size)
{
    if (!LxAccessible(Destination, Size, TRUE))
        return -14;
    RtlCopyMemory(Destination, Source, Size);
    return 0;
}

static inline LONG
LxCopyIn(PVOID Destination, const VOID *Source, SIZE_T Size)
{
    if (!LxAccessible((PVOID)Source, Size, FALSE))
        return -14;
    RtlCopyMemory(Destination, Source, Size);
    return 0;
}

ULONG LxGroup(VOID);
ULONG LxSession(VOID);
LONG LxSysInfo(PVOID Buffer);
ULONG LxThreadCount(VOID);
ULONG LxTaskId(ULONG Index);
ULONG LxTerminalId(VOID);
VOID LxSetTerminal(ULONG Session, ULONG Terminal);
BOOLEAN LxSessionGroup(ULONG Group);
ULONG LxParent(VOID);
LONG LxKill(LONG Pid, ULONG Signal);
BOOLEAN LxInterrupted(VOID);
extern CHAR LxName[16];
LONG_PTR LxMemoryCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E);
BOOLEAN LxInitialNoNewPrivileges(VOID);
ULONG LxFileLimit(VOID);
VOID LxBrokenPipe(VOID);
VOID LxRestoreWaitMask(ULONGLONG Mask, LONG_PTR Result);
