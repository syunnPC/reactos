/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 processor startup and executive initialization
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

VOID
KdpArm64Initialize(PVOID HalBase);

ULONG ProcessCount;
KIPCR KiInitialPcr;
static UCHAR DECLSPEC_ALIGN(16) KiBootStackData[KERNEL_STACK_SIZE];
static UCHAR DECLSPEC_ALIGN(16) KiDpcStackData[KERNEL_STACK_SIZE];
PVOID KiBootStack = KiBootStackData + sizeof(KiBootStackData);

static
CODE_SEG("INIT")
VOID
KiInitializeModuleList(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    static LDR_DATA_TABLE_ENTRY BootModules[3];
    PLIST_ENTRY Entry, Head = &LoaderBlock->LoadOrderListHead;
    ULONG Index;

    InitializeListHead(&PsLoadedModuleList);
    Entry = Head->Flink;
    for (Index = 0; Entry != Head && Index < RTL_NUMBER_OF(BootModules); Index++)
    {
        BootModules[Index] = *CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        InsertTailList(&PsLoadedModuleList, &BootModules[Index].InLoadOrderLinks);
        if (Index == 1)
            KdpArm64Initialize(BootModules[Index].DllBase);
        Entry = Entry->Flink;
    }
}

static
CODE_SEG("INIT")
VOID
KiInitializePcr(
    _Out_ PKIPCR Pcr,
    _In_ ULONG Number,
    _In_ PKTHREAD Thread,
    _In_ PVOID DpcStack)
{
    PKPRCB Prcb = &Pcr->Prcb;

    RtlZeroMemory(Pcr, sizeof(*Pcr));
    Pcr->Self = (PKPCR)Pcr;
    Pcr->LockArray = Prcb->LockQueue;
    Pcr->MajorVersion = PCR_MAJOR_VERSION;
    Pcr->MinorVersion = PCR_MINOR_VERSION;
    Pcr->StallScaleFactor = INITIAL_STALL_COUNT;
    Pcr->Idt[APC_LEVEL] = KiArm64ApcInterrupt;
    Pcr->Idt[DISPATCH_LEVEL] = KiArm64DispatchInterrupt;

    Prcb->MajorVersion = PRCB_MAJOR_VERSION;
    Prcb->MinorVersion = PRCB_MINOR_VERSION;
#ifndef CONFIG_SMP
    Prcb->BuildType |= PRCB_BUILD_UNIPROCESSOR;
#endif
#if DBG
    Prcb->BuildType |= PRCB_BUILD_DEBUG;
#endif
    Prcb->Number = Number;
    Prcb->LegacyNumber = (UCHAR)Number;
    Prcb->SetMember = (KAFFINITY)1 << Number;
    Prcb->MultiThreadProcessorSet = Prcb->SetMember;
    Prcb->MultiThreadSetMaster = Prcb;
    Prcb->ParentNode = KeNodeBlock[0];
    Prcb->CurrentThread = Prcb->IdleThread = Thread;
    Prcb->DpcStack = DpcStack;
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

CODE_SEG("INIT")
DECLSPEC_NORETURN
VOID
KiArm64StartProcessor(
    _Inout_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Number)
{
    PKIPCR Pcr = (PKIPCR)KeGetPcr();
    PKPRCB Prcb = &Pcr->Prcb;
    PKTHREAD Thread;
    PKPROCESS Process;
    PVOID DpcStack;
    ULONG_PTR Directory[2];

    if (Number == 0)
    {
        KeLoaderBlock = LoaderBlock;
        LoaderBlock->Prcb = (ULONG_PTR)Prcb;
        LoaderBlock->Thread = (ULONG_PTR)&KiInitialThread.Tcb;
        LoaderBlock->Process = (ULONG_PTR)&KiInitialProcess.Pcb;
        DpcStack = KiDpcStackData + sizeof(KiDpcStackData);
    }
    else
    {
        DpcStack = Prcb->DpcStack;
    }

    Thread = (PKTHREAD)LoaderBlock->Thread;
    Process = (PKPROCESS)LoaderBlock->Process;
    Thread->ApcState.Process = Process;
    Thread->InitialStack = (PVOID)LoaderBlock->KernelStack;
    Thread->StackBase = Thread->InitialStack;
    Thread->StackLimit = LoaderBlock->KernelStack - KERNEL_STACK_SIZE;
    KiInitializePcr(Pcr, Number, Thread, DpcStack);
    KiArm64InitializeTraps();
    KiArm64InitializeCpu();
    KiSaveProcessorControlState(&Prcb->ProcessorState);

    KiInitSpinLocks(Prcb, Number);
    PoInitializePrcb(Prcb);
    ExInitPoolLookasidePointers();
    if (Number == 0)
        KiInitializeModuleList(LoaderBlock);

    HalInitializeProcessor(Number, LoaderBlock);
    if (Number != 0)
    {
        KiInitMachineDependent();
    }
    else
    {
        KiPublishProcessor(Prcb);
        KdInitSystem(0, LoaderBlock);
        if (KdPollBreakIn())
            DbgBreakPointWithStatus(DBG_STATUS_CONTROL_C);
    }

    KfRaiseIrql(APC_LEVEL);
    if (Number == 0)
    {
        KiInitSystem();
        InitializeListHead(&KiProcessListHead);
        Directory[0] = KeArm64ReadRegister(ARM64_TTBR1_EL1);
        Directory[1] = 0;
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

    if (Number == 0)
    {
        KiTimeIncrementReciprocal = KiComputeReciprocal(KeMaximumIncrement, &KiTimeIncrementShiftCount);
    }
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
CODE_SEG("INIT")
VOID
NTAPI
KeStartAllProcessors(VOID)
{
    typedef struct _KAP_BOOT_DATA
    {
        KIPCR Pcr;
        ETHREAD Thread;
    } KAP_BOOT_DATA, *PKAP_BOOT_DATA;

    PLOADER_PARAMETER_BLOCK Loader = KeLoaderBlock;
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
            State->ContextFrame.Pc = (ULONG_PTR)KiSystemStartup;
            State->ContextFrame.Sp = (ULONG_PTR)Stack;
            State->ContextFrame.X0 = (ULONG_PTR)Loader;
            State->ContextFrame.Cpsr = ARM64_PSR_MODE_EL1H | ARM64_PSR_I | ARM64_PSR_F | ARM64_PSR_D | ARM64_PSR_A;
            Loader->KernelStack = (ULONG_PTR)Stack;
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
    Loader->KernelStack = OldStack;
    Loader->Thread = OldThread;
    Loader->Process = OldProcess;
}
#endif
