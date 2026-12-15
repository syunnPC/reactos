/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 boot processor and executive initialization
 */

#include <ntoskrnl.h>

ULONG ProcessCount;
PVOID KiBootStack;
static DECLSPEC_ALIGN(16) UCHAR KiDpcStack[KERNEL_STACK_SIZE + KERNEL_BSTORE_SIZE];

static
VOID
KiInitializeModuleList(_In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    static LDR_DATA_TABLE_ENTRY BootModules[3];
    PLIST_ENTRY Head = &LoaderBlock->LoadOrderListHead;
    PLIST_ENTRY Entry = Head->Flink;
    ULONG Index;

    InitializeListHead(&PsLoadedModuleList);
    for (Index = 0; Entry != Head && Index < RTL_NUMBER_OF(BootModules); Index++)
    {
        BootModules[Index] = *CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        InsertTailList(&PsLoadedModuleList, &BootModules[Index].InLoadOrderLinks);
        Entry = Entry->Flink;
    }
}

DECLSPEC_NORETURN
VOID
KiIa64StartProcessor(
    _Inout_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG_PTR Root)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKTHREAD Thread = Prcb->IdleThread;
    PKPROCESS Process = (PKPROCESS)LoaderBlock->Process;
    ULONG_PTR Directory[2] = {Root, 0};

    KeLoaderBlock = LoaderBlock;
    KiBootStack = (PVOID)LoaderBlock->KernelStack;
    Thread->ApcState.Process = Process;
    Thread->InitialStack = Thread->StackBase = KiBootStack;
    Thread->StackLimit = LoaderBlock->KernelStack - KERNEL_STACK_SIZE;

    Prcb->MajorVersion = PRCB_MAJOR_VERSION;
    Prcb->MinorVersion = PRCB_MINOR_VERSION;
#ifndef CONFIG_SMP
    Prcb->BuildType |= PRCB_BUILD_UNIPROCESSOR;
#endif
#if DBG
    Prcb->BuildType |= PRCB_BUILD_DEBUG;
#endif
    Prcb->Number = 0;
    Prcb->SetMember = Prcb->MultiThreadProcessorSet = 1;
    Prcb->MultiThreadSetMaster = Prcb;
    Prcb->ParentNode = KeNodeBlock[0];
    Prcb->ParentNode->ProcessorMask = Prcb->SetMember;
    Prcb->DpcStack = KiDpcStack + sizeof(KiDpcStack);
    Prcb->BootCycles = Prcb->StartCycles = KxQueryProcessorCycleTime();
    KiProcessorBlock[0] = Prcb;
    KeNumberProcessors = 1;
    KiInitMachineDependent();
    KiSaveProcessorControlState(&Prcb->ProcessorState);
    KiInitSpinLocks(Prcb, 0);
    PoInitializePrcb(Prcb);
    ExInitPoolLookasidePointers();
    KiInitializeModuleList(LoaderBlock);

    HalInitializeProcessor(0, LoaderBlock);
    KeActiveProcessors = Prcb->SetMember;
    KdInitSystem(0, LoaderBlock);
    if (KdPollBreakIn())
        DbgBreakPointWithStatus(DBG_STATUS_CONTROL_C);

    KfRaiseIrql(APC_LEVEL);
    KiInitSystem();
    InitializeListHead(&KiProcessListHead);
    KeInitializeProcess(Process, 0, MAXULONG_PTR, Directory, FALSE);
    Process->QuantumReset = MAXCHAR;
    KeInitializeThread(Process, Thread, NULL, NULL, NULL, NULL, NULL, KiBootStack);
    Thread->NextProcessor = Thread->IdealProcessor = 0;
    Thread->Priority = HIGH_PRIORITY;
    Thread->State = Running;
    Thread->Affinity = Prcb->SetMember;
    Thread->WaitIrql = DISPATCH_LEVEL;
    Process->ActiveProcessors = Prcb->SetMember;

    ExpInitializeExecutive(0, LoaderBlock);
    KiTimeIncrementReciprocal = KiComputeReciprocal(KeMaximumIncrement, &KiTimeIncrementShiftCount);
    Prcb->MaximumDpcQueueDepth = KiMaximumDpcQueueDepth;
    Prcb->MinimumDpcRate = KiMinimumDpcRate;
    Prcb->AdjustDpcThreshold = KiAdjustDpcThreshold;

    KfRaiseIrql(DISPATCH_LEVEL);
    KeSetPriorityThread(Thread, LOW_PRIORITY);
    KiAcquirePrcbLock(Prcb);
    if (!Prcb->NextThread)
        InterlockedOr64((PLONG64)&KiIdleSummary, Prcb->SetMember);
    KiReleasePrcbLock(Prcb);
    InterlockedExchangePointer((PVOID *)&LoaderBlock->Prcb, NULL);
    _enable();
    KiIdleLoop();
}
