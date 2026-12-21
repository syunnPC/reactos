/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 processor state and cache management
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#define ARM64_CLIDR_EL1     ARM64_SYSREG(3, 1, 0, 0, 1)
#define ARM64_CSSELR_EL1    ARM64_SYSREG(3, 2, 0, 0, 0)
#define ARM64_CCSIDR_EL1    ARM64_SYSREG(3, 1, 0, 0, 0)
#define ARM64_MMFR2_EL1     ARM64_SYSREG(3, 0, 0, 7, 2)
#define ARM64_ELR_EL1       ARM64_SYSREG(3, 0, 4, 0, 1)
#define ARM64_SPSR_EL1      ARM64_SYSREG(3, 0, 4, 0, 0)
#define ARM64_TPIDR_EL0     ARM64_SYSREG(3, 3, 13, 0, 2)

ULONG KiDmaIoCoherency;
ULONG KeLargestCacheLine;
ULONG KeDcacheFlushCount;
ULONG KeIcacheFlushCount;
volatile LONG KiTbFlushTimeStamp;

static
VOID
KiCacheGeometry(
    _In_ ULONG Selector,
    _Out_ PULONG Shift,
    _Out_ PULONG Ways,
    _Out_ PULONG Sets)
{
    ULONG64 Id;
    KeArm64WriteRegister(ARM64_CSSELR_EL1, Selector);
    __isb(_ARM64_BARRIER_SY);
    Id = KeArm64ReadRegister(ARM64_CCSIDR_EL1);
    *Shift = (Id & 7) + 4;
    if ((KeArm64ReadRegister(ARM64_MMFR2_EL1) >> 20) & 0xF)
    {
        *Ways = ((Id >> 3) & 0x1FFFFF) + 1;
        *Sets = ((Id >> 32) & 0xFFFFFF) + 1;
    }
    else
    {
        *Ways = ((Id >> 3) & 0x3FF) + 1;
        *Sets = ((Id >> 13) & 0x7FFF) + 1;
    }
}

CODE_SEG("INIT")
VOID
KiArm64InitializeCpu(VOID)
{
    PKIPCR Pcr = (PKIPCR)KeGetPcr();
    PKPRCB Prcb = &Pcr->Prcb;
    ULONG64 Midr = KeArm64ReadRegister(ARM64_MIDR_EL1);
    ULONG64 Features = KeArm64ReadRegister(ARM64_ID_AA64ISAR0_EL1);
    ULONG64 Debug = KeArm64ReadRegister(ARM64_ID_AA64DFR0_EL1);
    ULONG64 CacheId = KeArm64ReadRegister(ARM64_CLIDR_EL1);
    ULONG Level, Type, Instruction, Shift, Ways, Sets;
    PCACHE_DESCRIPTOR Cache;

    Prcb->CpuType = 8;
    Prcb->CpuID = TRUE;
    Prcb->CpuStep = ((Midr >> 12) & 0xF00) | (Midr & 0xF);
    Prcb->CpuVendor = Midr >> 24;
    Prcb->StartCycles = KxQueryProcessorCycleTime();
    Prcb->CycleCounterFrequency = KeArm64ReadRegister(ARM64_CNTFRQ_EL0);
    Prcb->MaxBreakpoints = ((Debug >> 12) & 0xF) + 1;
    Prcb->MaxWatchpoints = ((Debug >> 20) & 0xF) + 1;
    Prcb->FeatureBits = (ULONG)Features;
    Prcb->FeatureBitsHigh = Features >> 32;

    for (Level = 0; Level < 7; Level++, CacheId >>= 3)
    {
        Type = CacheId & 7;
        if (!Type)
            break;
        for (Instruction = (Type == 1);; Instruction++)
        {
            KiCacheGeometry(2 * Level + Instruction, &Shift, &Ways, &Sets);
            KeLargestCacheLine = max(KeLargestCacheLine, 1UL << Shift);
            if (Prcb->CacheCount < RTL_NUMBER_OF(Prcb->Cache))
            {
                Cache = &Prcb->Cache[Prcb->CacheCount++];
                Cache->Level = Level + 1;
                Cache->Type = Instruction ? CacheInstruction : (Type == 4 ? CacheUnified : CacheData);
                Cache->LineSize = 1UL << Shift;
                Cache->Associativity = min(Ways, MAXUCHAR);
                Cache->Size = (Ways * Sets) << Shift;
                if (Level == 1 && !Instruction)
                {
                    Pcr->SecondLevelCacheSize = Cache->Size;
                    Pcr->SecondLevelCacheAssociativity = Cache->Associativity;
                }
            }
            if (Instruction || Type != 3)
                break;
        }
    }
    KeArm64WriteRegister(ARM64_CSSELR_EL1, 0);
    __isb(_ARM64_BARRIER_SY);

    if (!Prcb->Number)
    {
        KeProcessorArchitecture = PROCESSOR_ARCHITECTURE_ARM64;
        KeProcessorLevel = Prcb->CpuType;
        KeProcessorRevision = Prcb->CpuStep;
        KeFeatureBits = Features;
        SharedUserData->NXSupportPolicy = NX_SUPPORT_POLICY_ALWAYSON;
        SharedUserData->ProcessorFeatures[PF_NX_ENABLED] = TRUE;
        SharedUserData->ProcessorFeatures[PF_ARM_VFP_32_REGISTERS_AVAILABLE] = TRUE;
        SharedUserData->ProcessorFeatures[PF_ARM_NEON_INSTRUCTIONS_AVAILABLE] = TRUE;
        SharedUserData->ProcessorFeatures[PF_ARM_DIVIDE_INSTRUCTION_AVAILABLE] = TRUE;
        SharedUserData->ProcessorFeatures[PF_ARM_64BIT_LOADSTORE_ATOMIC] = TRUE;
        SharedUserData->ProcessorFeatures[PF_ARM_V8_INSTRUCTIONS_AVAILABLE] = TRUE;
        SharedUserData->ProcessorFeatures[PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE] = ((Features >> 16) & 0xF) != 0;
        SharedUserData->ProcessorFeatures[PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE] =
            ((Features >> 4) & 0xF) >= 2 && ((Features >> 8) & 0xF) && ((Features >> 12) & 0xF);
    }
}

CODE_SEG("INIT")
VOID
NTAPI
KiInitMachineDependent(VOID)
{
    /* Permit EL0 reads of the virtual counter without exposing timer controls. */
    KeArm64WriteRegister(ARM64_CNTKCTL_EL1, KeArm64ReadRegister(ARM64_CNTKCTL_EL1) | 2);
    __isb(_ARM64_BARRIER_SY);
}

VOID
NTAPI
KiSaveProcessorControlState(
    _Out_ PKPROCESSOR_STATE State)
{
    PKARM64_ARCH_STATE Arch = &State->ArchState;
    PKSPECIAL_REGISTERS Special = &State->SpecialRegisters;

    Arch->Midr_El1 = KeArm64ReadRegister(ARM64_MIDR_EL1);
    Arch->Sctlr_El1 = KeArm64ReadRegister(ARM64_SCTLR_EL1);
    Arch->Cpacr_El1 = KeArm64ReadRegister(ARM64_CPACR_EL1);
    Arch->Tcr_El1 = KeArm64ReadRegister(ARM64_TCR_EL1);
    Arch->Ttbr0_El1 = KeArm64ReadRegister(ARM64_TTBR0_EL1);
    Arch->Ttbr1_El1 = KeArm64ReadRegister(ARM64_TTBR1_EL1);
    Arch->Esr_El1 = KeArm64ReadRegister(ARM64_ESR_EL1);
    Arch->Far_El1 = KeArm64ReadRegister(ARM64_FAR_EL1);
    Arch->Mair_El1 = KeArm64ReadRegister(ARM64_MAIR_EL1);
    Arch->Vbar_El1 = KeArm64ReadRegister(ARM64_VBAR_EL1);
    Special->Elr_El1 = KeArm64ReadRegister(ARM64_ELR_EL1);
    Special->Spsr_El1 = (ULONG)KeArm64ReadRegister(ARM64_SPSR_EL1);
    Special->Tpidr_El0 = KeArm64ReadRegister(ARM64_TPIDR_EL0);
    Special->Tpidrro_El0 = KeArm64ReadRegister(ARM64_TPIDRRO_EL0_REG);
    Special->Tpidr_El1 = KeArm64ReadRegister(ARM64_TPIDR_EL1);
}

VOID
NTAPI
KiRestoreProcessorControlState(
    _In_ PKPROCESSOR_STATE State)
{
    PKARM64_ARCH_STATE Arch = &State->ArchState;
    PKSPECIAL_REGISTERS Special = &State->SpecialRegisters;

    KeArm64WriteRegister(ARM64_ELR_EL1, Special->Elr_El1);
    KeArm64WriteRegister(ARM64_SPSR_EL1, Special->Spsr_El1);
    KeArm64WriteRegister(ARM64_TPIDR_EL0, Special->Tpidr_El0);
    KeArm64WriteRegister(ARM64_TPIDRRO_EL0_REG, Special->Tpidrro_El0);
    KeArm64WriteRegister(ARM64_TPIDR_EL1, Special->Tpidr_El1);
    KeArm64WriteRegister(ARM64_VBAR_EL1, Arch->Vbar_El1);
    KeArm64WriteRegister(ARM64_CPACR_EL1, Arch->Cpacr_El1);
    KeArm64WriteRegister(ARM64_MAIR_EL1, Arch->Mair_El1);
    KeArm64WriteRegister(ARM64_TCR_EL1, Arch->Tcr_El1);
    KiArm64SwitchAddressSpace(Arch->Ttbr1_El1);
    KeArm64WriteRegister(ARM64_SCTLR_EL1, Arch->Sctlr_El1);
    __isb(_ARM64_BARRIER_SY);
}

VOID
NTAPI
KeFlushRangeTb(PVOID BaseAddress, SIZE_T PageCount, BOOLEAN AllProcessors, BOOLEAN KernelSpace)
{
    /* Shared translation identifiers require architectural broadcast purges. */
    UNREFERENCED_PARAMETER(KernelSpace);
    if (PageCount > KE_TB_FLUSH_RANGE_LIMIT)
    {
        KeFlushEntireTb(TRUE, AllProcessors);
        return;
    }

    while (PageCount--)
    {
        KeArm64FlushTbEntry(BaseAddress);
        BaseAddress = (PUCHAR)BaseAddress + PAGE_SIZE;
    }
}

VOID
NTAPI
KeFlushEntireTb(BOOLEAN Invalid, BOOLEAN AllProcessors)
{
    if (AllProcessors)
        KeArm64FlushTbAll();
    else
        KeFlushCurrentTb();
    InterlockedIncrement(&KiTbFlushTimeStamp);
}

VOID
FASTCALL
KeZeroPages(PVOID Address, ULONG Size)
{
    RtlZeroMemory(Address, Size);
}

ULONG
NTAPI
KeGetRecommendedSharedDataAlignment(VOID)
{
    return KeLargestCacheLine;
}

VOID
NTAPI
KeSetDmaIoCoherency(ULONG Coherency)
{
    KiDmaIoCoherency = Coherency;
}

BOOLEAN
NTAPI
KeInvalidateAllCaches(VOID)
{
    ULONG Level, Shift, Sets, Ways, Set, Way, WayShift;
    ULONG64 Id, Operand, OldSelector;
    BOOLEAN Enable = KeDisableInterrupts();

    OldSelector = KeArm64ReadRegister(ARM64_CSSELR_EL1);
    Id = KeArm64ReadRegister(ARM64_CLIDR_EL1);
    __dsb(_ARM64_BARRIER_SY);
    for (Level = 0; Level < 7 && (Id & 7); Level++, Id >>= 3)
    {
        if ((Id & 7) == 1)
            continue;
        KiCacheGeometry(Level * 2, &Shift, &Ways, &Sets);
        WayShift = Ways == 1 ? 0 : __builtin_clz(Ways - 1);
        for (Way = 0; Way < Ways; Way++)
        {
            for (Set = 0; Set < Sets; Set++)
            {
                Operand = ((ULONG64)Way << WayShift) | ((ULONG64)Set << Shift) | (Level * 2);
                __asm__ __volatile__("dc cisw, %0" :: "r"(Operand) : "memory");
            }
        }
        __dsb(_ARM64_BARRIER_SY);
    }
    KeArm64WriteRegister(ARM64_CSSELR_EL1, OldSelector);
    __asm__ __volatile__("ic ialluis" ::: "memory");
    __dsb(_ARM64_BARRIER_SY);
    __isb(_ARM64_BARRIER_SY);
    KeRestoreInterrupts(Enable);
    return TRUE;
}

VOID
NTAPI
KeFlushIoBuffers(PMDL Mdl, BOOLEAN ReadOperation, BOOLEAN DmaOperation)
{
    PVOID Address;

    for (; Mdl; Mdl = Mdl->Next)
    {
        Address = MmGetSystemAddressForMdlSafe(Mdl, HighPagePriority);
        if (!Address)
        {
            KeInvalidateAllCaches();
            return;
        }
        if (DmaOperation)
            KeArm64SweepDcacheRange(Address, MmGetMdlByteCount(Mdl));
        if (ReadOperation && (Mdl->MdlFlags & MDL_IO_PAGE_READ))
            KeArm64SweepIcacheRange(Address, MmGetMdlByteCount(Mdl));
    }
    __dsb(_ARM64_BARRIER_SY);
}

VOID
__cdecl
KeSaveStateForHibernate(PKPROCESSOR_STATE State)
{
    RtlCaptureContext(&State->ContextFrame);
    KiSaveProcessorControlState(State);
}
