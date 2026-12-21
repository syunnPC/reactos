/*
 * PROJECT:     ReactOS Hardware Abstraction Layer
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     HAL Processor Routines
 * COPYRIGHT:   Copyright 2010 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include <smp.h>
#include <pseh/pseh2.h>
#define NDEBUG
#include <debug.h>

KAFFINITY HalpActiveProcessors;
KAFFINITY HalpDefaultInterruptAffinity;

/* PRIVATE FUNCTIONS *********************************************************/

VOID
NTAPI
HaliHaltSystem(VOID)
{
    /* Disable interrupts and halt the CPU */
    _disable();
    __halt();
}

#define MSR_PLATFORM_INFO          0xCE
#define MSR_PERF_CTL               0x199
#define MSR_TURBO_RATIO_LIMIT      0x1AD
#define MSR_ENERGY_PERF_BIAS       0x1B0
#define MSR_PM_ENABLE              0x770
#define MISC_EIST_ENABLE           (1ULL << 16)
#define MISC_EIST_LOCK             (1ULL << 20)
#define MISC_TURBO_DISABLE         (1ULL << 38)

CODE_SEG("INIT")
static BOOLEAN
HalpSupportsIntelPStates(VOID)
{
    int Info[4];
    ULONG Model;

    __cpuid(Info, 0);
    if (Info[0] < 6 || Info[1] != 0x756E6547 || Info[3] != 0x49656E69 ||
        Info[2] != 0x6C65746E) /* GenuineIntel */
        return FALSE;

    __cpuid(Info, 1);
    if ((Info[2] & (1U << 31)) || !(Info[2] & (1 << 7)) ||
        !(Info[3] & (1 << 5)) || ((Info[0] >> 8) & 15) != 6)
        return FALSE;

    /* Only Core/Xeon models with the ratio in PERF_CTL[15:8].
     * Atom, hybrid and older Core processors have different controls. */
    Model = ((Info[0] >> 12) & 0xF0) | ((Info[0] >> 4) & 15);
    switch (Model)
    {
        case 0x2A: case 0x2D: /* Sandy Bridge */
        case 0x3A: case 0x3E: /* Ivy Bridge */
        case 0x3C: case 0x3F: case 0x45: case 0x46: /* Haswell */
        case 0x3D: case 0x47: case 0x4F: case 0x56: /* Broadwell */
        case 0x4E: case 0x5E: case 0x55: /* Skylake */
        case 0x8E: case 0x9E: case 0xA5: case 0xA6: /* Kaby through Comet Lake */
        case 0x6A: case 0x6C: case 0x7D: case 0x7E: /* Ice Lake */
        case 0x8C: case 0x8D: case 0xA7: /* Tiger Lake, Rocket Lake */
            return TRUE;
        default:
            return FALSE;
    }
}

CODE_SEG("INIT")
static VOID
HalpInitializeIntelPStates(VOID)
{
    int Power[4];
    ULONG64 Misc, NewMisc, Control, Bias;
    ULONG Ratio, Turbo;

    if (!HalpSupportsIntelPStates())
        return;

    __cpuid(Power, 6);
    /* Firmware or a VMM can still restrict individual MSRs. Run at
     * PASSIVE_LEVEL, after trap handling is available on every CPU. */
    _SEH2_TRY
    {
        /* Leave a firmware-enabled hardware P-state policy alone. */
        if ((Power[0] & (1 << 7)) && (__readmsr(MSR_PM_ENABLE) & 1))
            _SEH2_LEAVE;

        Ratio = (__readmsr(MSR_PLATFORM_INFO) >> 8) & 0xFF;
        if (!Ratio)
            _SEH2_LEAVE;

        Misc = __readmsr(MSR_IA32_MISC_ENABLE);
        NewMisc = Misc;
        if (!(Misc & MISC_EIST_LOCK))
        {
            NewMisc |= MISC_EIST_ENABLE;
            if (Power[0] & (1 << 1))
                NewMisc &= ~MISC_TURBO_DISABLE;
            if (Misc != NewMisc)
                __writemsr(MSR_IA32_MISC_ENABLE, NewMisc);
        }
        if (!(NewMisc & MISC_EIST_ENABLE))
            _SEH2_LEAVE;

        if ((Power[0] & (1 << 1)) && !(NewMisc & MISC_TURBO_DISABLE))
        {
            Turbo = __readmsr(MSR_TURBO_RATIO_LIMIT) & 0xFF;
            if (Turbo > Ratio && Turbo != 0xFF)
                Ratio = Turbo;
        }

        Control = __readmsr(MSR_PERF_CTL);
        __writemsr(MSR_PERF_CTL, (Control & ~0xFF00ULL) | (Ratio << 8));
        if (Power[2] & (1 << 3))
        {
            Bias = __readmsr(MSR_ENERGY_PERF_BIAS);
            /* Balanced performance. Preserve a stronger firmware preference. */
            if ((Bias & 15) > 4)
                __writemsr(MSR_ENERGY_PERF_BIAS, (Bias & ~15ULL) | 4);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        DPRINT("CPU %lu declined P-state initialization\n", KeGetCurrentProcessorNumber());
    }
    _SEH2_END;
}

#ifdef _M_AMD64
CODE_SEG("INIT")
static ULONG
HalpGetSmtShift(VOID)
{
    int Info[4];
    static const ULONG TopologyLeaves[] = {0x1F, 0xB};
    ULONG MaxLeaf, Index, Threads, Shift;

    __cpuid(Info, 0);
    MaxLeaf = Info[0];
    for (Index = 0; Index < RTL_NUMBER_OF(TopologyLeaves); ++Index)
    {
        if (MaxLeaf < TopologyLeaves[Index])
            continue;

        __cpuidex(Info, TopologyLeaves[Index], 0);
        if (((Info[2] >> 8) & 0xFF) == 1 && (Info[1] & 0xFFFF))
            return Info[0] & 0x1F;
    }

    /* The AMD extended topology leaf reports threads per core on Zen. */
    __cpuid(Info, 0x80000000);
    if ((ULONG)Info[0] < 0x8000001E)
        return 0;
    __cpuid(Info, 0x80000001);
    if (!(Info[2] & (1 << 22)) || ((Info[0] >> 20) & 0xFF) < 8)
        return 0;

    __cpuid(Info, 0x8000001E);
    Threads = ((Info[1] >> 8) & 0xFF) + 1;
    for (Shift = 0; (1UL << Shift) < Threads; ++Shift)
        NOTHING;
    return Shift;
}

CODE_SEG("INIT")
static VOID
HalpInitializeSmtSets(VOID)
{
    ULONG Cpu, Other, Shift;
    PKPRCB Prcb, Master;
    KAFFINITY Set;

    Shift = HalpGetSmtShift();
    if (!Shift)
        return;

    /* Processor numbers need not be adjacent or in APIC ID order. */
    for (Cpu = 0; Cpu < KeNumberProcessors; ++Cpu)
    {
        Prcb = HalpProcessorIdentity[Cpu].ProcessorPrcb;
        Set = 0;
        Master = NULL;
        for (Other = 0; Other < KeNumberProcessors; ++Other)
        {
            if ((HalpProcessorIdentity[Cpu].LapicId >> Shift) ==
                (HalpProcessorIdentity[Other].LapicId >> Shift))
            {
                if (!Master)
                    Master = HalpProcessorIdentity[Other].ProcessorPrcb;
                Set |= (KAFFINITY)1 << Other;
            }
        }
        Prcb->MultiThreadSetMaster = Master;
        Prcb->MultiThreadProcessorSet = Set;
    }
}
#endif

/* FUNCTIONS *****************************************************************/

/*
 * @implemented
 */
BOOLEAN
NTAPI
HalAllProcessorsStarted(VOID)
{
    ULONG Cpu;

#ifdef _M_AMD64
    if (KeNumberProcessors > 1)
        HalpInitializeSmtSets();
#endif

    /* Without interrupt remapping, I/O APIC destinations are only 8 bits.
     * CPUs with larger x2APIC IDs can still receive IPIs and run threads. */
    for (Cpu = 0; Cpu < KeNumberProcessors; ++Cpu)
    {
        if (HalpProcessorIdentity[Cpu].LapicId >= 0xFF)
            InterlockedBitTestAndResetAffinity(&HalpDefaultInterruptAffinity, Cpu);
    }
    if (HalpSupportsIntelPStates())
    {
        for (Cpu = 0; Cpu < KeNumberProcessors; ++Cpu)
        {
            KeSetSystemAffinityThread((KAFFINITY)1 << Cpu);
            HalpInitializeIntelPStates();
        }
        KeRevertToUserAffinityThread();
    }
    return TRUE;
}

/*
 * @implemented
 */
VOID
NTAPI
HalProcessorIdle(VOID)
{
    /* Enable interrupts and halt the processor */
    _enable();
    __halt();
}

/* EOF */
