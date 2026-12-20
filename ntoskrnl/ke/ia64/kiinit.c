/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 processor and executive initialization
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

static
CODE_SEG("INIT")
VOID
KiPublishProcessor(_In_ PKPRCB Prcb)
{
    /* Startup is serialized by the loader block handoff. Publish the
     * initialized PRCB before making the processor a scheduling target. */
    KiProcessorBlock[Prcb->Number] = Prcb;
    __atomic_store_n(&KeNumberProcessors, Prcb->Number + 1, __ATOMIC_RELEASE);
    InterlockedOr64((PLONG64)&Prcb->ParentNode->ProcessorMask, Prcb->SetMember);
    InterlockedOr64((PLONG64)&KeActiveProcessors, Prcb->SetMember);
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
    ULONG Number = Prcb->Number;

    if (!Number)
    {
        KeLoaderBlock = LoaderBlock;
        KiBootStack = (PVOID)LoaderBlock->KernelStack;
        Prcb->DpcStack = KiDpcStack + sizeof(KiDpcStack);
    }
    Thread->ApcState.Process = Process;
    Thread->InitialStack = Thread->StackBase = (PVOID)LoaderBlock->KernelStack;
    Thread->StackLimit = LoaderBlock->KernelStack - KERNEL_STACK_SIZE;

    Prcb->MajorVersion = PRCB_MAJOR_VERSION;
    Prcb->MinorVersion = PRCB_MINOR_VERSION;
#ifndef CONFIG_SMP
    Prcb->BuildType |= PRCB_BUILD_UNIPROCESSOR;
#endif
#if DBG
    Prcb->BuildType |= PRCB_BUILD_DEBUG;
#endif
    Prcb->SetMember = Prcb->MultiThreadProcessorSet = (KAFFINITY)1 << Number;
    Prcb->MultiThreadSetMaster = Prcb;
    Prcb->ParentNode = KeNodeBlock[0];
    Prcb->BootCycles = Prcb->StartCycles = KxQueryProcessorCycleTime();
    KiInitMachineDependent();
    KiSaveProcessorControlState(&Prcb->ProcessorState);
    KiInitSpinLocks(Prcb, Number);
    PoInitializePrcb(Prcb);
    ExInitPoolLookasidePointers();
    if (!Number)
        KiInitializeModuleList(LoaderBlock);

    HalInitializeProcessor(Number, LoaderBlock);
    if (!Number)
    {
        KiPublishProcessor(Prcb);
        KdInitSystem(0, LoaderBlock);
        if (KdPollBreakIn())
            DbgBreakPointWithStatus(DBG_STATUS_CONTROL_C);
    }

    KfRaiseIrql(APC_LEVEL);
    if (!Number)
    {
        KiInitSystem();
        InitializeListHead(&KiProcessListHead);
        KeInitializeProcess(Process, 0, MAXULONG_PTR, Directory, FALSE);
        Process->QuantumReset = MAXCHAR;
    }
    KeInitializeThread(Process, Thread, NULL, NULL, NULL, NULL, NULL, Thread->InitialStack);
    Thread->NextProcessor = Thread->IdealProcessor = (UCHAR)Number;
    Thread->Priority = HIGH_PRIORITY;
    Thread->State = Running;
    Thread->Affinity = Prcb->SetMember;
    Thread->WaitIrql = DISPATCH_LEVEL;
    InterlockedOr64((PLONG64)&Process->ActiveProcessors, Prcb->SetMember);

    ExpInitializeExecutive(Number, LoaderBlock);
    if (!Number)
        KiTimeIncrementReciprocal = KiComputeReciprocal(KeMaximumIncrement, &KiTimeIncrementShiftCount);
    Prcb->MaximumDpcQueueDepth = KiMaximumDpcQueueDepth;
    Prcb->MinimumDpcRate = KiMinimumDpcRate;
    Prcb->AdjustDpcThreshold = KiAdjustDpcThreshold;

    KfRaiseIrql(DISPATCH_LEVEL);
    if (Number)
        KiPublishProcessor(Prcb);
    KeSetPriorityThread(Thread, LOW_PRIORITY);
    KiAcquirePrcbLock(Prcb);
    if (!Prcb->NextThread)
        InterlockedOr64((PLONG64)&KiIdleSummary, Prcb->SetMember);
    KiReleasePrcbLock(Prcb);
    InterlockedExchangePointer((PVOID *)&LoaderBlock->Prcb, NULL);
    _enable();
    KiIdleLoop();
}

#ifdef CONFIG_SMP
extern VOID KiIa64ApStartup(VOID);
extern UCHAR KiIa64VectorTable[];

CODE_SEG("INIT")
VOID
NTAPI
KeStartAllProcessors(VOID)
{
    typedef struct _KAP_BOOT_DATA
    {
        KIPCR Pcr;
        ETHREAD Thread;
        UCHAR Scratch[2 * PAGE_SIZE - 1];
    } KAP_BOOT_DATA, *PKAP_BOOT_DATA;

    PLOADER_PARAMETER_BLOCK Loader = KeLoaderBlock;
    PPLABEL_DESCRIPTOR Entry = (PPLABEL_DESCRIPTOR)KiIa64ApStartup;
    ULONG_PTR OldBStore = Loader->u.IA64.BStore;
    ULONG_PTR OldStack = Loader->KernelStack;
    ULONG_PTR OldThread = Loader->Thread;
    ULONG_PTR OldProcess = Loader->Process;
    ULONG Maximum = KeMaximumProcessors;
    PKAP_BOOT_DATA Data;
    PKPRCB Prcb;
    PKPROCESSOR_STATE State;
    PVOID Stack;
    LARGE_INTEGER Frequency, Start;

    if (KeNumprocSpecified)
        Maximum = min(Maximum, KeNumprocSpecified);
    if (KeBootprocSpecified)
        Maximum = min(Maximum, KeBootprocSpecified);

    while ((ULONG)KeNumberProcessors < Maximum)
    {
        Data = ExAllocatePoolZero(NonPagedPool, sizeof(*Data), TAG_KERNEL);
        if (!Data)
            break;

        Prcb = &Data->Pcr.Prcb;
        Stack = MmCreateKernelStack(FALSE, 0);
        Prcb->DpcStack = MmCreateKernelStack(FALSE, 0);
        if (Stack && Prcb->DpcStack)
        {
            State = &Prcb->ProcessorState;
            KiSaveProcessorControlState(State);
            State->SpecialRegisters.Kr[6] = KiInitialProcess.Pcb.DirectoryTableBase[0];
            State->ContextFrame.StIIP = Entry->EntryPoint;
            State->ContextFrame.IntGp = Entry->GlobalPointer;
            State->ContextFrame.StIPSR = IA64_PSR_BN | IA64_PSR_IT | IA64_PSR_RT | IA64_PSR_DT | IA64_PSR_IC;
            State->ContextFrame.IntSp = (ULONG_PTR)Stack - 16;
            State->ContextFrame.RsBSPSTORE = (ULONG_PTR)Stack - KERNEL_STACK_SIZE - KERNEL_BSTORE_SIZE;
            /* Supply the two pinned mappings to the physical rendezvous. */
            State->ContextFrame.IntT5 = (ULONG_PTR)KiIa64VectorTable;
            State->ContextFrame.IntT6 = ALIGN_UP_BY((ULONG_PTR)Data->Scratch, PAGE_SIZE);
            Loader->KernelStack = (ULONG_PTR)Stack;
            Loader->u.IA64.BStore = State->ContextFrame.RsBSPSTORE;
            Loader->Process = (ULONG_PTR)&KiInitialProcess.Pcb;
            Loader->Thread = (ULONG_PTR)&Data->Thread.Tcb;
            Loader->Prcb = (ULONG_PTR)Prcb;
            KeMemoryBarrier();
            if (HalStartNextProcessor(Loader, State))
            {
                /* Once firmware accepts the request, a late AP can still use
                 * the loader block and stacks. They cannot be reclaimed. */
                Start = KeQueryPerformanceCounter(&Frequency);
                while (__atomic_load_n(&Loader->Prcb, __ATOMIC_ACQUIRE))
                {
                    if (KeQueryPerformanceCounter(NULL).QuadPart - Start.QuadPart >= 10 * Frequency.QuadPart)
                        KeBugCheckEx(PHASE1_INITIALIZATION_FAILED, STATUS_IO_TIMEOUT, (ULONG_PTR)Prcb, 0, 0);
                    YieldProcessor();
                }
                continue;
            }
            Loader->Prcb = 0;
        }
        if (Prcb->DpcStack)
            MmDeleteKernelStack(Prcb->DpcStack, FALSE);
        if (Stack)
            MmDeleteKernelStack(Stack, FALSE);
        ExFreePoolWithTag(Data, TAG_KERNEL);
        break;
    }
    Loader->u.IA64.BStore = OldBStore;
    Loader->KernelStack = OldStack;
    Loader->Thread = OldThread;
    Loader->Process = OldProcess;
}
#endif
