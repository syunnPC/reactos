/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 thread startup and scheduling
 */

#include <ntoskrnl.h>

extern ULONG MmLargeStackSize;

C_ASSERT(sizeof(KSWITCH_FRAME) == 2032);
C_ASSERT(FIELD_OFFSET(KSWITCH_FRAME, S) == 96);
C_ASSERT(FIELD_OFFSET(KSWITCH_FRAME, Fp) == 176);
C_ASSERT(FIELD_OFFSET(KSWITCH_FRAME, HighFp) == 496);
C_ASSERT(sizeof(KSTART_FRAME) % STACK_ALIGN == 0);

VOID
NTAPI
KiInitializeContextThread(
    _Inout_ PKTHREAD Thread,
    _In_opt_ PKSYSTEM_ROUTINE SystemRoutine,
    _In_opt_ PKSTART_ROUTINE StartRoutine,
    _In_opt_ PVOID StartContext,
    _In_opt_ PCONTEXT Context)
{
    PPLABEL_DESCRIPTOR Entry = (PPLABEL_DESCRIPTOR)KiIa64ThreadEntry;
    PKSTART_FRAME Start;
    PKSWITCH_FRAME Switch;
    PKTRAP_FRAME Trap;
    PKEXCEPTION_FRAME Exception;
    PVOID Stack = Thread->InitialStack;

    Thread->PreviousMode = KernelMode;
    Thread->KernelStack = Stack;
    if (!SystemRoutine)
        return;

    if (Context)
    {
        Trap = KeGetTrapFrame(Thread);
        Exception = KeGetExceptionFrame(Thread);
        RtlZeroMemory(Exception, sizeof(*Exception) + sizeof(*Trap));
        /* The new thread's high bank is restored on its first switch. */
        KeContextToTrapFrame(
            Context, Exception, Trap, Context->ContextFlags & ~CONTEXT_HIGHER_FLOATING_POINT, UserMode);
        Trap->IntTeb = (ULONG_PTR)Thread->Teb;
        Trap->PreviousMode = UserMode;
        Thread->TrapFrame = Trap;
        Thread->PreviousMode = UserMode;
        Stack = Exception;
    }

    Start = (PKSTART_FRAME)Stack - 1;
    Start->SystemRoutine = SystemRoutine;
    Start->StartRoutine = StartRoutine;
    Start->StartContext = StartContext;
    Start->UserThread = Context != NULL;
    Switch = (PKSWITCH_FRAME)Start - 1;
    RtlZeroMemory(Switch, sizeof(*Switch));
    Switch->Return = Entry->EntryPoint;
    Switch->Gp = Entry->GlobalPointer;
    Switch->Rsc = 3;
    Switch->BspStore = Thread->LargeStack ? (ULONG_PTR)Thread->StackBase - MmLargeStackSize - KERNEL_LARGE_BSTORE_SIZE
                                          : Thread->StackLimit - KERNEL_BSTORE_SIZE;
    Switch->KernelBStore = Switch->BspStore;
    Switch->Fpsr = 0x0009804C0270033FULL;
    Switch->Teb = (ULONG_PTR)Thread->Teb;
    if (Context && (Context->ContextFlags & (CONTEXT_HIGHER_FLOATING_POINT & ~CONTEXT_IA64)))
        RtlCopyMemory(Switch->HighFp, &Context->FltF32, sizeof(Switch->HighFp));
    Thread->KernelStack = Switch;
}

VOID
NTAPI
KiSwapProcess(_In_ PKPROCESS NewProcess, _In_ PKPROCESS OldProcess)
{
    BOOLEAN Enabled = KeDisableInterrupts();
    KAFFINITY Mask = KeGetCurrentPrcb()->SetMember;

    InterlockedOr64((PLONG64)&NewProcess->ActiveProcessors, Mask);
    __asm__ __volatile__("mov ar.k6 = %0;; srlz.d;;"
                         :: "r" (NewProcess->DirectoryTableBase[0]) : "memory");
    /* Only this processor changed its root. Interrupts are still masked. */
    KeFlushCurrentTb();
    InterlockedAnd64((PLONG64)&OldProcess->ActiveProcessors, ~Mask);
    KeRestoreInterrupts(Enabled);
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
KiResumeThread(_In_ PKTHREAD OldThread, _In_ KIRQL WaitIrql)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKTHREAD Thread = Prcb->CurrentThread;
    PKPROCESS OldProcess = OldThread->ApcState.Process;
    ULONG64 Now = KxQueryProcessorCycleTime();
    ULONG64 Elapsed = Now - Prcb->StartCycles;

    if (Thread->ApcState.Process != OldProcess)
        KiSwapProcess(Thread->ApcState.Process, OldProcess);

    __asm__ __volatile__("mov ar.k3 = %0;;"
                         :: "r" (Thread->InitialStack) : "memory");
    ((PETHREAD)OldThread)->CycleTime += Elapsed;
    InterlockedAdd64((PLONG64) & ((PEPROCESS)OldProcess)->CycleTime, Elapsed);
    Prcb->StartCycles = Now;
    Prcb->KeContextSwitches++;
    Thread->ContextSwitches++;
    return KiCompleteThreadSwitch(OldThread, Thread, WaitIrql);
}

DECLSPEC_NORETURN
VOID
KiIa64ThreadStartup(_In_ PKTHREAD OldThread, _In_ PKSTART_FRAME Start)
{
    PKTHREAD Thread = KeGetCurrentThread();

    KiResumeThread(OldThread, APC_LEVEL);
    _enable();
    KeLowerIrql(APC_LEVEL);
    Start->SystemRoutine(Start->StartRoutine, Start->StartContext);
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
    OldThread = KiIa64SwitchStack(&OldThread->KernelStack, &NewThread->KernelStack, OldThread);
    Apc = KiResumeThread(OldThread, WaitIrql);
    KeRestoreInterrupts(Enable);
    return Apc;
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
KiDispatchInterrupt(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();

    _disable();
    if (Prcb->DpcData[DPC_NORMAL].DpcQueueDepth || Prcb->TimerRequest || Prcb->DeferredReadyListHead.Next)
    {
        KiIa64RetireDpcList(Prcb, Prcb->DpcStack, (PUCHAR)Prcb->DpcStack - KERNEL_STACK_SIZE - KERNEL_BSTORE_SIZE);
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
        if (Prcb->NextThread || Prcb->DpcData[DPC_NORMAL].DpcQueueDepth || Prcb->TimerRequest ||
            Prcb->DeferredReadyListHead.Next)
        {
            HalClearSoftwareInterrupt(DISPATCH_LEVEL);
            KiDispatchInterrupt();
        }
        else
        {
            Prcb->PowerState.IdleFunction(&Prcb->PowerState);
        }
    }
}
