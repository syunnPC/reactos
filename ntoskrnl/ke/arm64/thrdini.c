/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 thread startup and scheduling
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

C_ASSERT(sizeof(KSWITCH_FRAME) == 176);
C_ASSERT(FIELD_OFFSET(KSWITCH_FRAME, D8) == 16);
C_ASSERT(FIELD_OFFSET(KSWITCH_FRAME, X19) == 80);
C_ASSERT(FIELD_OFFSET(KSWITCH_FRAME, Return) == 168);
C_ASSERT(sizeof(KTRAP_FRAME) % 16 == 0);
C_ASSERT(sizeof(KEXCEPTION_FRAME) % 16 == 0);

PKTHREAD
KiArm64SwitchStack(PVOID *OldStack, PVOID *NewStack, PKTHREAD OldThread);
VOID
KiRetireDpcListInDpcStack(PKPRCB Prcb, PVOID Stack);

VOID
NTAPI
KiInitializeContextThread(
    _Inout_ PKTHREAD Thread,
    _In_opt_ PKSYSTEM_ROUTINE SystemRoutine,
    _In_opt_ PKSTART_ROUTINE StartRoutine,
    _In_opt_ PVOID StartContext,
    _In_opt_ PCONTEXT Context)
{
    PKSTART_FRAME Start;
    PKSWITCH_FRAME Switch;
    PKTRAP_FRAME Trap;
    PKEXCEPTION_FRAME Exception;
    PVOID Stack = Thread->InitialStack;

    Thread->PreviousMode = KernelMode;
    Thread->KernelStack = Stack;

    /* The idle thread is already executing on this stack. */
    if (!SystemRoutine)
        return;

    if (Context)
    {
        Trap = KeGetTrapFrame(Thread);
        Exception = KeGetExceptionFrame(Thread);
        RtlZeroMemory(Exception, sizeof(*Exception) + sizeof(*Trap));
        KeContextToTrapFrame(Context, Exception, Trap, Context->ContextFlags, UserMode);
        Trap->X18 = (ULONG_PTR)Thread->Teb;
        Trap->VfpState = (ULONG_PTR)Exception->V;
        Trap->PreviousMode = UserMode;
        Exception->TrapFrame = (ULONG_PTR)Trap;
        Thread->TrapFrame = Trap;
        Thread->PreviousMode = UserMode;
        Stack = Exception;
    }

    Start = (PKSTART_FRAME)Stack - 1;
    Start->SystemRoutine = (ULONG_PTR)SystemRoutine;
    Start->StartRoutine = (ULONG_PTR)StartRoutine;
    Start->StartContext = (ULONG_PTR)StartContext;
    Start->UserThread = Context != NULL;

    Switch = (PKSWITCH_FRAME)Start - 1;
    RtlZeroMemory(Switch, sizeof(*Switch));
    Switch->Return = (ULONG_PTR)KiThreadStartup;
    Thread->KernelStack = Switch;
}

VOID
NTAPI
KiSwapProcess(
    _In_ PKPROCESS NewProcess,
    _In_ PKPROCESS OldProcess)
{
    BOOLEAN Enable = KeDisableInterrupts();
    KAFFINITY Mask = KeGetCurrentPrcb()->SetMember;

    InterlockedOr64((PLONG64)&NewProcess->ActiveProcessors, Mask);
    KiArm64SwitchAddressSpace(NewProcess->DirectoryTableBase[0]);
    InterlockedAnd64((PLONG64)&OldProcess->ActiveProcessors, ~Mask);
    KeRestoreInterrupts(Enable);
}

static
BOOLEAN
KiCompleteThreadSwitch(_In_ PKTHREAD OldThread, _In_ PKTHREAD Thread, _In_ KIRQL WaitIrql)
{
    __atomic_store_n(&OldThread->SwapBusy, FALSE, __ATOMIC_RELEASE);

    if (Thread->ApcState.KernelApcPending)
    {
        if (!Thread->SpecialApcDisable && WaitIrql == PASSIVE_LEVEL)
            return TRUE;

        HalRequestSoftwareInterrupt(APC_LEVEL);
    }
    return FALSE;
}

static
BOOLEAN
KiResumeThread(
    _In_ PKTHREAD OldThread,
    _In_ KIRQL WaitIrql)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKTHREAD Thread = Prcb->CurrentThread;
    PKPROCESS OldProcess = OldThread->ApcState.Process;
    ULONG64 Now = KxQueryProcessorCycleTime();
    ULONG64 Elapsed = Now - Prcb->StartCycles;

    if (Thread->ApcState.Process != OldProcess)
        KiSwapProcess(Thread->ApcState.Process, OldProcess);

    ((PETHREAD)OldThread)->CycleTime += Elapsed;
    InterlockedAdd64((PLONG64) & ((PEPROCESS)OldProcess)->CycleTime, Elapsed);
    Prcb->StartCycles = Now;
    Prcb->KeContextSwitches++;
    Thread->ContextSwitches++;
    KeGetPcr()->NtTib.Self = (PNT_TIB)Thread->Teb;
    return KiCompleteThreadSwitch(OldThread, Thread, WaitIrql);
}

DECLSPEC_NORETURN
VOID
KiThreadStartup(
    _In_ PKTHREAD OldThread)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKSTART_FRAME Start = (PKSTART_FRAME)((PKSWITCH_FRAME)Thread->KernelStack + 1);

    KiResumeThread(OldThread, APC_LEVEL);
    _enable();
    KeLowerIrql(APC_LEVEL);
    ((PKSYSTEM_ROUTINE)Start->SystemRoutine)((PKSTART_ROUTINE)Start->StartRoutine, (PVOID)Start->StartContext);
    if (!Start->UserThread)
        KeBugCheck(NO_USER_MODE_CONTEXT);
    KiExceptionExit(KeGetTrapFrame(Thread), KeGetExceptionFrame(Thread));
}

BOOLEAN
FASTCALL
KiSwapContext(
    _In_ KIRQL WaitIrql,
    _In_ PKTHREAD OldThread)
{
    PKTHREAD NewThread = KeGetCurrentThread();
    BOOLEAN Enable, Apc;

    if (KeGetCurrentPrcb()->DpcRoutineActive)
        KeBugCheckEx(
            ATTEMPTED_SWITCH_FROM_DPC, (ULONG_PTR)OldThread, (ULONG_PTR)NewThread, (ULONG_PTR)OldThread->InitialStack,
            0);

#ifdef CONFIG_SMP
    /* A wait may complete after the dispatcher lock is dropped but before
     * the switch. The outgoing thread owns its own SwapBusy flag. */
    if (NewThread == OldThread)
        return KiCompleteThreadSwitch(OldThread, NewThread, WaitIrql);

    while (__atomic_load_n(&NewThread->SwapBusy, __ATOMIC_ACQUIRE))
        YieldProcessor();
#endif
    Enable = KeDisableInterrupts();
    OldThread = KiArm64SwitchStack(&OldThread->KernelStack, &NewThread->KernelStack, OldThread);
    Apc = KiResumeThread(OldThread, WaitIrql);
    KeRestoreInterrupts(Enable);
    return Apc;
}

VOID
NTAPI
KiArm64ApcInterrupt(VOID)
{
    KiDeliverApc(KernelMode, NULL, NULL);
}

static
VOID
KiDispatchReadyThread(
    _In_ PKPRCB Prcb)
{
    PKTHREAD OldThread, NewThread;
    KIRQL OldIrql = KeRaiseIrqlToSynchLevel();

    KiAcquirePrcbLock(Prcb);
    NewThread = Prcb->NextThread;
    if (NewThread)
    {
        OldThread = Prcb->CurrentThread;
        KiSetThreadSwapBusy(OldThread);
        Prcb->NextThread = NULL;
        Prcb->CurrentThread = NewThread;
        NewThread->State = Running;
        if (OldThread != Prcb->IdleThread)
        {
            OldThread->WaitReason = WrDispatchInt;
            KxQueueReadyThread(OldThread, Prcb);
        }
        else
        {
            KiReleasePrcbLock(Prcb);
        }
        KiSwapContext(APC_LEVEL, OldThread);
    }
    else
    {
        KiReleasePrcbLock(Prcb);
    }
    KeLowerIrql(OldIrql);
}

VOID
NTAPI
KiArm64DispatchInterrupt(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();

    _disable();
    if (Prcb->DpcData[DPC_NORMAL].DpcQueueDepth || Prcb->TimerRequest || Prcb->DeferredReadyListHead.Next)
    {
        KiRetireDpcListInDpcStack(Prcb, Prcb->DpcStack);
    }
    _enable();

    if (Prcb->QuantumEnd)
    {
        Prcb->QuantumEnd = FALSE;
        KiQuantumEnd();
    }
    else if (Prcb->NextThread)
    {
        KiDispatchReadyThread(Prcb);
    }
}

DECLSPEC_NORETURN
VOID
KiIdleLoop(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();

    for (;;)
    {
        _disable();
        if (KeGetPcr()->DispatchInterrupt || Prcb->NextThread || Prcb->DpcData[DPC_NORMAL].DpcQueueDepth ||
            Prcb->TimerRequest || Prcb->DeferredReadyListHead.Next)
        {
            HalClearSoftwareInterrupt(DISPATCH_LEVEL);
            KiArm64DispatchInterrupt();
        }
        else
        {
            Prcb->PowerState.IdleFunction(&Prcb->PowerState);
        }
    }
}
