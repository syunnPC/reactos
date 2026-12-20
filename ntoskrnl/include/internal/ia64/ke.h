/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 kernel definitions
 */

#pragma once

#include "intrin_i.h"

#define KD_BREAKPOINT_TYPE unsigned __int128
#define KD_BREAKPOINT_VALUE 0
#define KD_BREAKPOINT_SIZE 16

NTSTATUS
KdpCopyBreakpoint(
    _In_ ULONG_PTR Address,
    _Inout_ KD_BREAKPOINT_TYPE *Content,
    _In_ BOOLEAN Write);

#define KeGetTrapFrame(Thread) ((PKTRAP_FRAME)(Thread)->InitialStack - 1)
#define KeGetExceptionFrame(Thread) ((PKEXCEPTION_FRAME)KeGetTrapFrame(Thread) - 1)
#define KeGetContextSwitches(Prcb) ((Prcb)->KeContextSwitches)
#define KiGetSecondLevelDCacheSize() (KeGetPcr()->SecondLevelCacheSize)
#define KeGetTrapFrameInterruptState(Trap) (!!((Trap)->StIPSR & IA64_PSR_I))
#define KiUserTrap(Trap) (!!((Trap)->StIPSR & IA64_PSR_CPL))
#define KiGetPreviousMode(Trap) (KiUserTrap(Trap) ? UserMode : KernelMode)
#define KiGetLinkedTrapFrame(Trap) ((PKTRAP_FRAME)(Trap)->TrapFrame)
#define KeGetTrapFrameStackRegister(Trap) ((Trap)->IntSp)
#define KeGetTrapFrameFrameRegister(Trap) ((Trap)->RsBSP)
#define KeGetContextStackRegister(Context) ((Context)->IntSp)
#define KeGetContextFrameRegister(Context) ((Context)->RsBSP)
#define KeSetContextFrameRegister(Context, Frame) ((Context)->RsBSP = (Frame))
#define KeGetContextReturnRegister(Context) ((Context)->IntV0)
#define KeSetContextReturnRegister(Context, Value) ((Context)->IntV0 = (Value))
#define KeGetContextPc(Context) ((Context)->StIIP | (((Context)->StIPSR & IA64_PSR_RI) >> 41))
#define KeGetTrapFramePc(Trap) KeGetContextPc(Trap)

/* A break fault records the issuing slot, not the return address. */
FORCEINLINE
VOID
KiIa64AdvanceBreak(_Inout_ PKTRAP_FRAME Trap)
{
    if ((Trap->StIPSR & IA64_PSR_RI) == (2ULL << 41))
    {
        Trap->StIPSR &= ~IA64_PSR_RI;
        Trap->StIIP += 16;
    }
    else
    {
        Trap->StIPSR += 1ULL << 41;
    }
}

FORCEINLINE
VOID
KeSetContextPc(_Inout_ PCONTEXT Context, _In_ ULONG_PTR Pc)
{
    Context->StIIP = Pc & ~15ULL;
    Context->StIPSR = (Context->StIPSR & ~IA64_PSR_RI) | ((Pc & 3) << 41);
}

FORCEINLINE
PKTHREAD
_KeGetCurrentThread(VOID)
{
    return KeGetCurrentPrcb()->CurrentThread;
}

FORCEINLINE
PULONG_PTR
KiGetUserModeStackAddress(VOID)
{
    return &_KeGetCurrentThread()->TrapFrame->IntSp;
}

FORCEINLINE
VOID
KiRundownThread(_Inout_ PKTHREAD Thread)
{
    /* An exiting thread must not expose its last user frame to a debugger. */
    Thread->TrapFrame = NULL;
}

VOID
KiIa64DispatchTrap(
    ULONG Vector,
    PKTRAP_FRAME Trap,
    PKEXCEPTION_FRAME Exception);

VOID
KiGetTrapContext(
    PKTRAP_FRAME Trap,
    PCONTEXT Context);

VOID
KiSetTrapContext(
    PKTRAP_FRAME Trap,
    PCONTEXT Context,
    KPROCESSOR_MODE Mode);

VOID
KiIa64ExternalInterrupt(
    PKTRAP_FRAME Trap);

VOID
KiIa64Exception(
    ULONG Vector,
    PKTRAP_FRAME Trap,
    PKEXCEPTION_FRAME Exception);

ULONG_PTR
KiIa64SystemService(
    PKTRAP_FRAME Trap);

VOID
KiIa64FlushUserBatch(VOID);

DECLSPEC_NORETURN VOID
KiIa64RestoreTrap(PKEXCEPTION_FRAME Exception);
DECLSPEC_NORETURN VOID
KiExceptionExit(PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception);

/* An RNAT word occupies every 64th slot in the backing store. */
FORCEINLINE
ULONG_PTR
KiIa64AdvanceBsp(_In_ ULONG_PTR Bsp, _In_ LONG Count)
{
    LONG Slots = (LONG)((Bsp >> 3) & 63) + Count;
    LONG Collections = (Slots < 0 ? Slots - 62 : Slots) / 63;

    return Bsp + (Count + Collections) * (LONG_PTR)sizeof(ULONG_PTR);
}

VOID
NTAPI
HalpFlushEntireTb(VOID);

#ifdef CONFIG_SMP
#define KeFlushProcessTb() KeFlushEntireTb(TRUE, TRUE)
#else
#define KeFlushProcessTb() HalpFlushEntireTb()
#endif

BOOLEAN
KiProcessorFreezeHandler(PKTRAP_FRAME TrapFrame, PKEXCEPTION_FRAME ExceptionFrame);

#ifdef KDBG
BOOLEAN
KdbpIa64DispatchException(ULONG Vector, PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception);
#endif

FORCEINLINE
VOID
Ki386PerfEnd(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();

    DbgPrint(
        "Boot elapsed %I64u ITC ticks, %lu interrupts, %lu services, %lu switches\n",
        KxQueryProcessorCycleTime() - Prcb->BootCycles, Prcb->InterruptCount, Prcb->KeSystemCalls,
        Prcb->KeContextSwitches);
}

typedef struct DECLSPEC_ALIGN(16) _KSWITCH_FRAME
{
    ULONG64 Pfs, Return, Gp, BspStore, Rnat, Rsc;
    ULONG64 Unat, Lc, Predicates, Fpsr, Teb, IntNats;
    ULONG64 S[4], B[5], KernelBStore;
    FLOAT128 Fp[20];
    FLOAT128 HighFp[96];
} KSWITCH_FRAME, *PKSWITCH_FRAME;

typedef struct _KSTART_FRAME
{
    PKSYSTEM_ROUTINE SystemRoutine;
    PKSTART_ROUTINE StartRoutine;
    PVOID StartContext;
    BOOLEAN UserThread;
} KSTART_FRAME, *PKSTART_FRAME;

PKTHREAD
KiIa64SwitchStack(
    PVOID *OldStack,
    PVOID *NewStack,
    PKTHREAD OldThread);

VOID
KiIa64ThreadEntry(VOID);

VOID
KiIa64RetireDpcList(
    PKPRCB Prcb,
    PVOID Stack,
    PVOID BStore);

typedef struct _KCALLOUT_FRAME
{
    PVOID CallbackStack;
    PVOID InitialStack;
    PKTRAP_FRAME TrapFrame;
    PKSWITCH_FRAME Stack;
    PVOID *OutputBuffer;
    PULONG OutputLength;
    KEXCEPTION_FRAME Exception;
    KTRAP_FRAME Trap;
} KCALLOUT_FRAME, *PKCALLOUT_FRAME;

typedef VOID (*PKIA64_CONTINUATION)(PKSWITCH_FRAME Stack, PVOID Argument);
ULONG_PTR
KiIa64SaveStack(
    PKIA64_CONTINUATION Routine,
    PVOID Argument);

DECLSPEC_NORETURN VOID
KiIa64ResumeStack(PKSWITCH_FRAME Stack, ULONG_PTR Result);
VOID
KiIa64SetUserDispatcher(
    PKTRAP_FRAME Trap,
    PPLABEL_DESCRIPTOR Dispatcher,
    PVOID Stack);
