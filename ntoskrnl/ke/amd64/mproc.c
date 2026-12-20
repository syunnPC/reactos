/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Architecture specific source file to hold multiprocessor functions
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>

#define NDEBUG
#include <debug.h>

typedef struct _APINFO
{
    KIPCR Pcr;
    ETHREAD Thread;
    KTSS64 Tss;
    DECLSPEC_ALIGN(16) KGDTENTRY64 Gdt[128];
    DECLSPEC_ALIGN(16) KIDTENTRY64 Idt[256];
    DECLSPEC_ALIGN(16) UCHAR DoubleFaultStack[KERNEL_STACK_SIZE];
    DECLSPEC_ALIGN(16) UCHAR MachineCheckStack[KERNEL_STACK_SIZE];
    DECLSPEC_ALIGN(16) UCHAR NmiStack[KERNEL_STACK_SIZE];
} APINFO, *PAPINFO;

CODE_SEG("INIT")
VOID
NTAPI
KeStartAllProcessors(VOID)
{
    PLOADER_PARAMETER_BLOCK Loader = KeLoaderBlock;
    ULONG_PTR OldStack = Loader->KernelStack, OldThread = Loader->Thread;
    ULONG_PTR OldPrcb = Loader->Prcb, OldProcess = Loader->Process;
    ULONG Maximum = KeMaximumProcessors;
    ULONG Cpu;
    PAPINFO Ap;
    PKPROCESSOR_STATE State;
    PVOID Stack, DpcStack;
    ULONGLONG Start;

    if (KeNumprocSpecified)
        Maximum = min(Maximum, KeNumprocSpecified);
    if (KeBootprocSpecified)
        Maximum = min(Maximum, KeBootprocSpecified);

    for (Cpu = 1; Cpu < Maximum; ++Cpu)
    {
        Ap = ExAllocatePoolZero(NonPagedPool, sizeof(*Ap), TAG_KERNEL);
        if (!Ap)
            break;

        Stack = MmCreateKernelStack(FALSE, 0);
        DpcStack = MmCreateKernelStack(FALSE, 0);
        if (!Stack || !DpcStack)
            goto Cleanup;

        KiInitializeProcessorBootStructures(Cpu, &Ap->Pcr, Ap->Gdt, Ap->Idt,
                                            &Ap->Tss, &Ap->Thread.Tcb, Stack,
                                            DpcStack, Ap->DoubleFaultStack + KERNEL_STACK_SIZE,
                                            Ap->NmiStack + KERNEL_STACK_SIZE,
                                            Ap->MachineCheckStack + KERNEL_STACK_SIZE);

        State = &Ap->Pcr.Prcb.ProcessorState;
        KiSaveProcessorControlState(State);
        State->SpecialRegisters.MsrGsBase = (ULONG_PTR)&Ap->Pcr;
        State->SpecialRegisters.MsrGsSwap = (ULONG_PTR)&Ap->Pcr;
        State->SpecialRegisters.Gdtr.Base = Ap->Gdt;
        State->SpecialRegisters.Idtr.Base = Ap->Idt;
        State->SpecialRegisters.Tr = KGDT64_SYS_TSS;
        State->ContextFrame.SegCs = KGDT64_R0_CODE;
        State->ContextFrame.SegSs = KGDT64_R0_DATA;
        State->ContextFrame.SegDs = KGDT64_R3_DATA | RPL_MASK;
        State->ContextFrame.Rcx = (ULONG_PTR)Loader;
        State->ContextFrame.Rsp = (ULONG_PTR)Stack - 5 * sizeof(ULONG_PTR);
        State->ContextFrame.Rip = (ULONG_PTR)KiSystemStartup;
        State->ContextFrame.EFlags = 2;

        Loader->KernelStack = (ULONG_PTR)Stack;
        Loader->Prcb = (ULONG_PTR)&Ap->Pcr.Prcb;
        Loader->Thread = (ULONG_PTR)&Ap->Thread.Tcb;
        Loader->Process = (ULONG_PTR)&KiInitialProcess.Pcb;
        KeMemoryBarrier();
        if (!HalStartNextProcessor(Loader, State))
            goto Cleanup;

        Start = KeQueryInterruptTime();
        while (*(volatile ULONG_PTR *)&Loader->Prcb)
        {
            /* Once dispatched, an AP may still be using its stack and tables. */
            if (KeQueryInterruptTime() - Start > 100000000ULL)
                KeBugCheckEx(PHASE1_INITIALIZATION_FAILED, STATUS_IO_TIMEOUT, Cpu, 0, 0);
            YieldProcessor();
        }
        KeMemoryBarrier();
        continue;

Cleanup:
        if (Stack)
            MmDeleteKernelStack(Stack, FALSE);
        if (DpcStack)
            MmDeleteKernelStack(DpcStack, FALSE);
        ExFreePoolWithTag(Ap, TAG_KERNEL);
        break;
    }

    Loader->KernelStack = OldStack;
    Loader->Thread = OldThread;
    Loader->Process = OldProcess;
    Loader->Prcb = OldPrcb;
    DPRINT1("SMP: %u processors online, mask %p\n", KeNumberProcessors, (PVOID)KeActiveProcessors);
}
