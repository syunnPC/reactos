/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Processor and platform initialization
 */

#include "hal.h"

static KAFFINITY HalpProcessors;
static KAFFINITY HalpTimers;

static VOID
HalpInitializeCaches(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    HALP_RESULT Summary = HalpCallPal(HalpPalEntry, PAL_CACHE_SUMMARY, 0, 0);
    HALP_RESULT Info;
    PCACHE_DESCRIPTOR Cache;
    ULONG Level, Type, Shift;

    if (Summary.Status < 0)
        return;

    Prcb->CacheCount = 0;
    for (Level = 0; Level < Summary.Value; ++Level)
    {
        /* PAL identifies instruction caches as 1 and data or unified caches as 2. */
        for (Type = 2; Type; --Type)
        {
            if (Prcb->CacheCount == RTL_NUMBER_OF(Prcb->Cache))
                return;
            Info = HalpCallPal(HalpPalEntry, PAL_CACHE_INFO, Level, Type);
            Shift = (Info.Value >> 16) & 0xFF;
            if (Info.Status < 0 || Shift >= 16)
                continue;

            Cache = &Prcb->Cache[Prcb->CacheCount++];
            Cache->Level = Level + 1;
            Cache->Type = Info.Value & 1 ? CacheUnified : Type == 2 ? CacheData : CacheInstruction;
            Cache->LineSize = 1UL << Shift;
            Cache->Associativity = (UCHAR)(Info.Value >> 8);
            Cache->Size = (ULONG)Info.Value2;
            if (Level == 1 && Type == 2)
            {
                KeGetPcr()->SecondLevelCacheSize = Cache->Size;
                KeGetPcr()->SecondLevelCacheAssociativity = Cache->Associativity;
            }
            if (Cache->Type == CacheUnified)
                break;
        }
    }
}

BOOLEAN
NTAPI
HalpIa64FlushCaches(VOID)
{
    HALP_RESULT Result;

    /* Request a complete, non-interruptible flush with initial progress zero. */
    __mf();
    Result = HalpCallPal(HalpPalEntry, PAL_CACHE_FLUSH, PAL_CACHE_TYPE_INSTRUCTION_DATA, PAL_CACHE_FLUSH_INVALIDATE);
    __asm__ volatile("sync.i;; srlz.i;;" ::: "memory");
    return Result.Status == 0;
}

static VOID
HalpInitializePurge(VOID)
{
    PHALP_PROCESSOR_DATA Data = HalpProcessorData();
    HALP_RESULT Info = HalpCallPal(HalpPalEntry, PAL_PTCE_INFO, 0, 0);

    Data->PurgeBase = Info.Value;
    Data->OuterCount = Info.Value2 >> 32;
    Data->InnerCount = (ULONG)Info.Value2;
    Data->OuterStride = Info.Value3 >> 32;
    Data->InnerStride = (ULONG)Info.Value3;
    if (Info.Status < 0 || !Data->OuterCount || !Data->InnerCount)
        KeBugCheck(HAL_INITIALIZATION_FAILED);
}

VOID
NTAPI
HalpFlushEntireTb(VOID)
{
    ULONG64 Psr = HalpMaskInterrupts();
    PHALP_PROCESSOR_DATA Data = HalpProcessorData();
    ULONG64 Address = Data->PurgeBase;
    ULONG Outer = Data->OuterCount, Inner = Data->InnerCount;
    ULONG OuterStride = Data->OuterStride, InnerStride = Data->InnerStride;
    ULONG Index;

    /* PAL specifies the outer stride relative to the end of the inner walk. */
    while (Outer--)
    {
        for (Index = 0; Index < Inner; ++Index)
        {
            __asm__ volatile("ptc.e %0;;" :: "r"(Address) : "memory");
            Address += InnerStride;
        }
        Address += OuterStride;
    }
    __asm__ volatile("srlz.i;;" ::: "memory");
    HalpRestoreInterrupts(Psr);
}

VOID
NTAPI
HalInitializeProcessor(ULONG ProcessorNumber, PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    HALP_WRITE_REG(cr.itv, HALP_MASKED);
    HalpSetIrql(KeGetCurrentIrql());
    HalpLocalId[ProcessorNumber] = HALP_READ_REG(cr.lid) & 0xFFFF0000;

    if (!ProcessorNumber && !HalpInitializeFirmware(&LoaderBlock->u.IA64))
        KeBugCheck(HAL_INITIALIZATION_FAILED);
    HalpInitializePurge();
    HalpInitializeCaches();
    if (!HalpInitializeCounter())
        KeBugCheck(HAL_INITIALIZATION_FAILED);

    __atomic_fetch_or(&HalpProcessors, (KAFFINITY)1 << ProcessorNumber, __ATOMIC_RELEASE);
}

BOOLEAN
NTAPI
HalInitSystem(ULONG BootPhase, PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    ULONG Processor = KeGetCurrentProcessorNumber();
    KAFFINITY Bit = (KAFFINITY)1 << Processor;

    if (BootPhase > 1 || !(__atomic_load_n(&HalpProcessors, __ATOMIC_ACQUIRE) & Bit))
        return FALSE;

    if (BootPhase == 0 && !Processor)
    {
        HalInitPnpDriver = HalpInitPnpDriver;
        HalpInitializeDma();
    }

    if (!(__atomic_load_n(&HalpTimers, __ATOMIC_ACQUIRE) & Bit))
    {
        HalpStartClock();
        __atomic_fetch_or(&HalpTimers, Bit, __ATOMIC_RELEASE);
    }
    if (BootPhase == 1 && !Processor && !HalpInitializePci(&LoaderBlock->u.IA64))
        return FALSE;
    return HALP_READ_REG(cr.itv) == HALP_TIMER_VECTOR;
}

BOOLEAN
NTAPI
HalAllProcessorsStarted(VOID)
{
    KAFFINITY Processors = __atomic_load_n(&HalpProcessors, __ATOMIC_ACQUIRE);

    return Processors && Processors == __atomic_load_n(&HalpTimers, __ATOMIC_ACQUIRE);
}

VOID
NTAPI
HalProcessorIdle(VOID)
{
    HalpCallPal(HalpPalEntry, PAL_HALT_LIGHT, 0, 0);
    HalpRestoreInterrupts(PSR_I);
}
