/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interval time counter, clock and profiling interrupts
 */

#include "hal.h"

#define TIME_UNITS_PER_SECOND 10000000
#define MAX_INCREMENT 100000
#define MIN_INCREMENT 10000

static ULONG HalpRequestedIncrement = MAX_INCREMENT;
static ULONG HalpProfileInterval = 78125;

static ULONG64
HalpFrequency(ULONG64 Base, ULONG64 Ratio)
{
    ULONG Numerator = Ratio >> 32;
    ULONG Denominator = (ULONG)Ratio;

    if (!Denominator || !Numerator || Base > ~0ULL / Numerator)
        return 0;
    return Base * Numerator / Denominator;
}

BOOLEAN
HalpInitializeCounter(VOID)
{
    HALP_RESULT Base = HalpCallSal(SAL_FREQ_BASE, 0, 0, 0, 0);
    HALP_RESULT Ratios = HalpCallPal(HalpPalEntry, PAL_FREQ_RATIOS, 0, 0);
    PHALP_PROCESSOR_DATA Clock = HalpProcessorData();
    PKPRCB Prcb = KeGetCurrentPrcb();

    if (Base.Status < 0 || Ratios.Status < 0)
        return FALSE;

    Clock->Frequency = HalpFrequency(Base.Value, Ratios.Value3);
    if (Clock->Frequency < TIME_UNITS_PER_SECOND / MIN_INCREMENT)
        return FALSE;

    Prcb->CycleCounterFrequency = Clock->Frequency;
    Prcb->MHz = HalpFrequency(Base.Value, Ratios.Value) / 1000000;
    KeGetPcr()->StallScaleFactor = (Clock->Frequency + 999999) / 1000000;
    return TRUE;
}

LARGE_INTEGER
NTAPI
KeQueryPerformanceCounter(PLARGE_INTEGER Frequency)
{
    LARGE_INTEGER Counter;

    if (Frequency)
        Frequency->QuadPart = HalpProcessorData()->Frequency;
    Counter.QuadPart = HALP_READ_REG(ar.itc);
    return Counter;
}

VOID
NTAPI
KeStallExecutionProcessor(ULONG MicroSeconds)
{
    ULONG64 Frequency = HalpProcessorData()->Frequency;
    ULONG64 Ticks = Frequency * (MicroSeconds / 1000000) + (Frequency * (MicroSeconds % 1000000) + 999999) / 1000000;
    ULONG64 Start = HALP_READ_REG(ar.itc);

    while (HALP_READ_REG(ar.itc) - Start < Ticks)
        YieldProcessor();
}

ULONG
NTAPI
HalSetTimeIncrement(ULONG Increment)
{
    Increment = min(max(Increment, MIN_INCREMENT), MAX_INCREMENT);
    __atomic_store_n(&HalpRequestedIncrement, Increment, __ATOMIC_RELEASE);
    return Increment;
}

static VOID
HalpAdvanceClock(PHALP_PROCESSOR_DATA Clock)
{
    ULONG64 Ticks;

    /* KeUpdateRunTime charges a full tick. Only the BSP accumulates partial ticks. */
    Clock->Increment = !KeGetCurrentProcessorNumber() ?
                       __atomic_load_n(&HalpRequestedIncrement, __ATOMIC_ACQUIRE) : MAX_INCREMENT;
    Ticks = Clock->Frequency * Clock->Increment + Clock->Fraction;
    Clock->Deadline += Ticks / TIME_UNITS_PER_SECOND;
    Clock->Fraction = Ticks % TIME_UNITS_PER_SECOND;
}

static VOID
HalpProgramTimer(PHALP_PROCESSOR_DATA Clock)
{
    ULONG64 Match = Clock->Deadline;
    ULONG64 Now, Delay = KeGetPcr()->StallScaleFactor;

    if (Clock->ProfileDeadline && (LONG64)(Clock->ProfileDeadline - Match) < 0)
        Match = Clock->ProfileDeadline;

    /* ITM compares for equality. Retry a missed match without moving logical time. */
    for (;;)
    {
        HALP_WRITE_REG(cr.itm, Match);
        Now = HALP_READ_REG(ar.itc);
        if ((LONG64)(Match - Now) > 0)
            break;
        Match = Now + Delay;
        Delay *= 2;
    }
}

VOID
HalpStartClock(VOID)
{
    PHALP_PROCESSOR_DATA Clock = HalpProcessorData();

    if (!KeGetCurrentProcessorNumber())
        KeSetTimeIncrement(MAX_INCREMENT, MIN_INCREMENT);

    Clock->Deadline = HALP_READ_REG(ar.itc);
    HalpAdvanceClock(Clock);
    HALP_WRITE_REG(cr.itv, HALP_TIMER_VECTOR);
    HalpProgramTimer(Clock);
}

ULONG_PTR
NTAPI
HalSetProfileInterval(ULONG_PTR Interval)
{
    Interval = min(max(Interval, 1000), TIME_UNITS_PER_SECOND);
    __atomic_store_n(&HalpProfileInterval, (ULONG)Interval, __ATOMIC_RELEASE);
    return Interval;
}

static ULONG64
HalpProfilePeriod(PHALP_PROCESSOR_DATA Clock)
{
    ULONG Interval = __atomic_load_n(&HalpProfileInterval, __ATOMIC_ACQUIRE);

    return (Clock->Frequency * Interval + TIME_UNITS_PER_SECOND - 1) / TIME_UNITS_PER_SECOND;
}

VOID
NTAPI
HalStartProfileInterrupt(KPROFILE_SOURCE Source)
{
    ULONG64 Psr;
    PHALP_PROCESSOR_DATA Clock;

    if (Source != ProfileTime)
        return;

    Psr = HalpMaskInterrupts();
    Clock = HalpProcessorData();
    Clock->ProfileDeadline = HALP_READ_REG(ar.itc) + HalpProfilePeriod(Clock);
    HalpProgramTimer(Clock);
    HalpRestoreInterrupts(Psr);
}

VOID
NTAPI
HalStopProfileInterrupt(KPROFILE_SOURCE Source)
{
    ULONG64 Psr;

    if (Source != ProfileTime)
        return;

    Psr = HalpMaskInterrupts();
    HalpProcessorData()->ProfileDeadline = 0;
    HalpProgramTimer(HalpProcessorData());
    HalpRestoreInterrupts(Psr);
}

VOID
HalpClockInterrupt(PKTRAP_FRAME TrapFrame, KIRQL OldIrql)
{
    PHALP_PROCESSOR_DATA Clock = HalpProcessorData();
    ULONG64 Now = HALP_READ_REG(ar.itc);
    ULONG64 Period;
    ULONG Increment;

    if (Clock->ProfileDeadline && (LONG64)(Now - Clock->ProfileDeadline) >= 0)
    {
        Period = HalpProfilePeriod(Clock);
        Clock->ProfileDeadline += ((Now - Clock->ProfileDeadline) / Period + 1) * Period;
        HalpSetIrql(PROFILE_LEVEL);
        KeProfileInterruptWithSource(TrapFrame, ProfileTime);
        HalpSetIrql(CLOCK_LEVEL);
    }

    while ((LONG64)(Now - Clock->Deadline) >= 0)
    {
        Increment = Clock->Increment;
        HalpAdvanceClock(Clock);
        if (!KeGetCurrentProcessorNumber())
            KeUpdateSystemTime(TrapFrame, Increment, OldIrql);
        else
            KeUpdateRunTime(TrapFrame, OldIrql);
    }
    HalpProgramTimer(Clock);
}
