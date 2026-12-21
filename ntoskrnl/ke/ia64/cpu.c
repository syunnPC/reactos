/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 processor and translation state
 */

#include <ntoskrnl.h>

KIPCR KiInitialPcr;
UCHAR KiInitialScratch[2 * PAGE_SIZE - 1];

DECLSPEC_NORETURN
VOID
KiIa64StartProcessor(PLOADER_PARAMETER_BLOCK LoaderBlock, ULONG_PTR Root);

DECLSPEC_NORETURN
VOID
KiIa64PrepareProcessor(
    _Inout_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG_PTR Root)
{
    PKIPCR Pcr = &KiInitialPcr;
    PPLABEL_DESCRIPTOR Dispatch = (PPLABEL_DESCRIPTOR)KiIa64DispatchTrap;

    if (KeNumberProcessors)
    {
        Pcr = CONTAINING_RECORD((PKPRCB)LoaderBlock->Prcb, KIPCR, Prcb);
    }
    else
    {
        LoaderBlock->Prcb = (ULONG_PTR)&Pcr->Prcb;
        LoaderBlock->Thread = (ULONG_PTR)&KiInitialThread.Tcb;
        LoaderBlock->Process = (ULONG_PTR)&KiInitialProcess.Pcb;
    }

    Pcr->Self = Pcr;
    Pcr->MajorVersion = PCR_MAJOR_VERSION;
    Pcr->MinorVersion = PCR_MINOR_VERSION;
    Pcr->LockArray = Pcr->Prcb.LockQueue;
    Pcr->Prcb.CurrentThread = Pcr->Prcb.IdleThread = (PKTHREAD)LoaderBlock->Thread;
    Pcr->Prcb.LegacyNumber = Pcr->Prcb.Number = KeNumberProcessors;

    __asm__ __volatile__("mov ar.k7 = %0;; mov ar.k5 = %1;; mov ar.k4 = %2;;"
                         "mov ar.k3 = %3;; mov ar.k2 = %4;;"
                         :: "r" (Pcr), "r" (Dispatch->EntryPoint),
                            "r" (Dispatch->GlobalPointer), "r" (LoaderBlock->KernelStack),
                            "r" (LoaderBlock->u.IA64.BStore) : "memory");
    KiIa64StartProcessor(LoaderBlock, Root);
}

#define KiReadRegister(Name, Value) \
    __asm__ __volatile__("mov %0 = " #Name ";;" : "=r" (Value))

VOID
NTAPI
KiSaveProcessorControlState(_Out_ PKPROCESSOR_STATE State)
{
    PKSPECIAL_REGISTERS Control = &State->SpecialRegisters;
    ULONG Index;

    KiReadRegister(cr.dcr, Control->Dcr);
    KiReadRegister(cr.iva, Control->Iva);
    KiReadRegister(cr.pta, Control->Pta);
    KiReadRegister(cr.tpr, Control->Tpr);
    KiReadRegister(cr.itv, Control->Itv);
    KiReadRegister(cr.itm, Control->Itm);
    for (Index = 0; Index < 8; Index++)
    {
        __asm__ __volatile__("mov %0 = rr[%1];;" : "=r" (Control->Rr[Index])
                             : "r" ((ULONG64)Index << 61));
    }
    KiReadRegister(ar.k0, Control->Kr[0]);
    KiReadRegister(ar.k1, Control->Kr[1]);
    KiReadRegister(ar.k2, Control->Kr[2]);
    KiReadRegister(ar.k3, Control->Kr[3]);
    KiReadRegister(ar.k4, Control->Kr[4]);
    KiReadRegister(ar.k5, Control->Kr[5]);
    KiReadRegister(ar.k6, Control->Kr[6]);
    KiReadRegister(ar.k7, Control->Kr[7]);
}

#define KiRestoreRegister(Name, Value) \
    do { \
        KiReadRegister(Name, Current); \
        if (Current != (Value)) \
            __asm__ __volatile__("mov " #Name " = %0;; srlz.d;;" :: "r" (Value) : "memory"); \
    } while (0)

VOID
NTAPI
KiRestoreProcessorControlState(_In_ PKPROCESSOR_STATE State)
{
    PKSPECIAL_REGISTERS Control = &State->SpecialRegisters;
    ULONG64 Current, Address;
    ULONG Index;

    KiRestoreRegister(cr.dcr, Control->Dcr);
    KiRestoreRegister(cr.iva, Control->Iva);
    KiRestoreRegister(cr.pta, Control->Pta);
    KiRestoreRegister(cr.tpr, Control->Tpr);
    KiRestoreRegister(cr.itv, Control->Itv);
    KiRestoreRegister(cr.itm, Control->Itm);
    KiRestoreRegister(ar.k0, Control->Kr[0]);
    KiRestoreRegister(ar.k1, Control->Kr[1]);
    KiRestoreRegister(ar.k2, Control->Kr[2]);
    KiRestoreRegister(ar.k3, Control->Kr[3]);
    KiRestoreRegister(ar.k4, Control->Kr[4]);
    KiRestoreRegister(ar.k5, Control->Kr[5]);
    KiRestoreRegister(ar.k6, Control->Kr[6]);
    KiRestoreRegister(ar.k7, Control->Kr[7]);
    for (Index = 0; Index < RTL_NUMBER_OF(Control->Rr); Index++)
    {
        Address = (ULONG64)Index << 61;
        __asm__ __volatile__("mov %0 = rr[%1];;" : "=r" (Current) : "r" (Address));
        if (Current != Control->Rr[Index])
            __asm__ __volatile__("mov rr[%0] = %1;; srlz.i;;"
                                 :: "r" (Address), "r" (Control->Rr[Index]) : "memory");
    }
    __asm__ __volatile__("srlz.i;;" ::: "memory");
}

VOID
NTAPI
KiSaveProcessorState(_In_opt_ PKTRAP_FRAME Trap, _In_opt_ PKEXCEPTION_FRAME Exception)
{
    PKPROCESSOR_STATE State = &KeGetCurrentPrcb()->ProcessorState;

    if (Trap)
    {
        State->ContextFrame.ContextFlags =
            CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT | CONTEXT_EXCEPTION_ACTIVE;
        KeTrapFrameToContext(Trap, Exception, &State->ContextFrame);
    }
    else
    {
        /* A processor polling for freeze has no interrupt frame. */
        RtlCaptureContext(&State->ContextFrame);
    }
    KiSaveProcessorControlState(State);
}

VOID
NTAPI
KiRestoreProcessorState(_Out_opt_ PKTRAP_FRAME Trap, _Out_opt_ PKEXCEPTION_FRAME Exception)
{
    PKPROCESSOR_STATE State = &KeGetCurrentPrcb()->ProcessorState;

    if (Trap)
    {
        KeContextToTrapFrame(
            &State->ContextFrame, Exception, Trap, State->ContextFrame.ContextFlags, KiGetPreviousMode(Trap));
    }
    KiRestoreProcessorControlState(State);
}

VOID
NTAPI
KiInitMachineDependent(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    ULONG64 Id[5];
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Id); Index++)
        __asm__ __volatile__("mov %0 = cpuid[%1];;" : "=r" (Id[Index]) : "r" (Index));

    RtlCopyMemory(Prcb->VendorString, Id, 16);
    Prcb->VendorString[16] = 0;
    Prcb->CpuID = TRUE;
    Prcb->CpuType = (UCHAR)(Id[3] >> 24);
    Prcb->CpuStep = (USHORT)(Id[3] >> 8);
    Prcb->FeatureBits = (ULONG)Id[4];
    Prcb->FeatureBitsHigh = (ULONG)(Id[4] >> 32);
    if (Prcb->Number == 0)
    {
        KeProcessorArchitecture = PROCESSOR_ARCHITECTURE_IA64;
        KeProcessorLevel = (UCHAR)Prcb->CpuType;
        KeProcessorRevision = Prcb->CpuStep;
        KeFeatureBits = Id[4];
    }
}

volatile LONG KiTbFlushTimeStamp;

VOID
NTAPI
KeFlushCurrentTb(VOID)
{
    HalpFlushEntireTb();
}

VOID
NTAPI
KeFlushSingleTb(PVOID Address, BOOLEAN AllProcessors)
{
    ULONG_PTR Size = PAGE_SHIFT << 2;

#ifdef CONFIG_SMP
    if (AllProcessors && KeNumberProcessors > 1)
    {
        static KSPIN_LOCK PurgeLock;
        BOOLEAN Enabled = KeDisableInterrupts();

        /* All CPUs use the same RIDs. Serialize global purges, including
         * completion, without waiting on a remote interrupt handler. */
        while (__atomic_exchange_n(&PurgeLock, 1, __ATOMIC_ACQUIRE))
            YieldProcessor();
        __asm__ volatile("mf;; ptc.ga %0, %1;; srlz.d;; srlz.i;;"
                         :: "r"(Address), "r"(Size) : "memory");
        __atomic_store_n(&PurgeLock, 0, __ATOMIC_RELEASE);
        KeRestoreInterrupts(Enabled);
        return;
    }
#endif
    __asm__ volatile("ptc.l %0, %1;; srlz.i;;" :: "r"(Address), "r"(Size) : "memory");
}

static
ULONG_PTR
NTAPI
KiFlushLocalTb(_In_ ULONG_PTR Argument)
{
    UNREFERENCED_PARAMETER(Argument);
    KeFlushCurrentTb();
    return 0;
}

VOID
NTAPI
KeFlushRangeTb(PVOID BaseAddress, SIZE_T PageCount, BOOLEAN AllProcessors, BOOLEAN KernelSpace)
{
    /* The physical walker must see the cleared PTEs before the purge. */
    KeMemoryBarrier();
    UNREFERENCED_PARAMETER(KernelSpace);
    if (PageCount > KE_TB_FLUSH_RANGE_LIMIT)
    {
        KeFlushEntireTb(TRUE, AllProcessors);
        return;
    }

    while (PageCount--)
    {
        KeFlushSingleTb(BaseAddress, AllProcessors);
        BaseAddress = (PUCHAR)BaseAddress + PAGE_SIZE;
    }
}

VOID
NTAPI
KeFlushEntireTb(BOOLEAN Invalid, BOOLEAN AllProcessors)
{
    UNREFERENCED_PARAMETER(Invalid);
    if (AllProcessors && KeNumberProcessors > 1)
        KeIpiGenericCall(KiFlushLocalTb, 0);
    else
        KeFlushCurrentTb();

    InterlockedIncrement(&KiTbFlushTimeStamp);
}

VOID
NTAPI
KeFlushIoBuffers(PMDL Mdl, BOOLEAN ReadOperation, BOOLEAN DmaOperation)
{
    PFN_NUMBER *Frames;
    ULONG Index, Pages;

    for (; Mdl; Mdl = Mdl->Next)
    {
        if (!DmaOperation && !(ReadOperation && (Mdl->MdlFlags & MDL_IO_PAGE_READ)))
            continue;

        Frames = MmGetMdlPfnArray(Mdl);
        Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));
        for (Index = 0; Index < Pages; Index++)
            KeSweepICache((PVOID)((6ULL << 61) | (Frames[Index] << PAGE_SHIFT)), PAGE_SIZE);
    }
    KeMemoryBarrier();
}

ULONG
NTAPI
KeGetRecommendedSharedDataAlignment(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    ULONG Index, Alignment = MEMORY_ALLOCATION_ALIGNMENT;

    for (Index = 0; Index < Prcb->CacheCount; Index++)
    {
        if (Prcb->Cache[Index].Type != CacheInstruction)
            Alignment = max(Alignment, Prcb->Cache[Index].LineSize);
    }
    return Alignment;
}

ULONG KiDmaIoCoherency;

VOID
NTAPI
KeSetDmaIoCoherency(_In_ ULONG Coherency)
{
    KiDmaIoCoherency = Coherency;
}

VOID
FASTCALL
KeZeroPages(_Out_writes_bytes_(Size) PVOID Address, _In_ ULONG Size)
{
    RtlZeroMemory(Address, Size);
}

VOID
__cdecl
KeSaveStateForHibernate(_Out_ PKPROCESSOR_STATE State)
{
    RtlCaptureContext(&State->ContextFrame);
    KiSaveProcessorControlState(State);
}

BOOLEAN NTAPI HalpIa64FlushCaches(VOID);

static
ULONG_PTR
NTAPI
KiFlushProcessorCaches(_In_ ULONG_PTR Failure)
{
    if (!HalpIa64FlushCaches())
        InterlockedExchange((PLONG)Failure, TRUE);

    return 0;
}

BOOLEAN
NTAPI
KeInvalidateAllCaches(VOID)
{
    LONG Failure = FALSE;

    if (KeNumberProcessors == 1)
        return HalpIa64FlushCaches();
    KeIpiGenericCall(KiFlushProcessorCaches, (ULONG_PTR)&Failure);
    return !Failure;
}
