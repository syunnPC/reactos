/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Signal delivery and thread state
 */

#pragma once

#define LX_BIT(Signal) (1ULL << ((Signal) - 1))
#define LX_UNBLOCKABLE (LX_BIT(9) | LX_BIT(19))
#define LX_SIGEXIT 0x4c580000
#define LX_SIGCHLD 17
#define LX_SA_NOCLDWAIT 2
#define LX_SA_RESTART 0x10000000

#include <pshpack4.h>
typedef struct
{
    ULONG_PTR Handler, Flags;
#ifndef _M_IA64
    ULONG_PTR Restorer;
#endif
    ULONGLONG Mask;
} LX_ACTION;
#include <poppack.h>

typedef struct
{
    LONG Signal, Error, Code;
#ifdef _WIN64
    ULONG Pad;
#endif
    union
    {
        struct
        {
            ULONG Pid, Uid;
            LONG Status;
        } Sender;
        ULONG_PTR Address;
        UCHAR Data[128 - 2 * sizeof(ULONG) - sizeof(ULONG_PTR)];
    };
} LX_SIGINFO;
C_ASSERT(sizeof(LX_SIGINFO) == 128);

typedef struct
{
    ULONG_PTR Base;
    ULONG Flags;
    SIZE_T Size;
} LX_STACK;

typedef struct _LX_SIGNAL_THREAD
{
    struct _LX_SIGNAL_THREAD *Next;
    ULONG Tid;
    volatile LONG Busy;
    ULONGLONG Mask, RestoreMask;
    BOOLEAN Restore, Suspended, Leader, NoNewPrivileges;
    CHAR Name[16];
    LX_STACK Stack;
} LX_SIGNAL_THREAD;

extern LX_ACTION LxActions[65];
extern ULONG LxDeathSignal;
LX_SIGNAL_THREAD *LxCurrentSignals(VOID);
#ifdef _M_IA64
VOID LxStopSignalWorker(VOID);
NTSTATUS LxCreateSignalWorker(VOID);
#endif
NTSTATUS LxStartSignals(BOOLEAN Fork);
VOID LxRegisterThread(LX_SIGNAL_THREAD *Thread);
VOID LxRemoveThread(LX_SIGNAL_THREAD *Thread, BOOLEAN Group);
VOID LxRegisterChild(ULONG Id);
VOID LxForgetChild(ULONG Id);
VOID LxChildSignal(ULONG Id, LONG Code);
BOOLEAN LxCheckChildren(VOID);
VOID LxSignalExit(ULONG Signal);
LONG LxJobStatus(ULONG Id, BOOLEAN Stops, BOOLEAN Continues, BOOLEAN Peek);
LONG LxJobControl(ULONG Number, LONG Pid, LONG Group);
LONG_PTR LxSignalCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, PULONG_PTR Args);
VOID LxDispatchSignals(PULONG_PTR Args, LONG_PTR Result);
VOID LxSignalContext(PCONTEXT Context, PULONG_PTR Args, LONG_PTR Result, BOOLEAN Restart);
ULONG_PTR LxSignalSp(PULONG_PTR Args);
BOOLEAN LxGuestContext(PCONTEXT Context);
BOOLEAN LxBuildFrame(LX_SIGNAL_THREAD *Thread, PCONTEXT Context, LX_ACTION *Action, LX_SIGINFO *Info);
LONG LxReturnSignal(PULONG_PTR Args);
LONG NTAPI LxException(PEXCEPTION_POINTERS Exception);
