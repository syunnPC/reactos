/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/apic/tsc.c
 * PURPOSE:         HAL Routines for TSC handling
 * PROGRAMMERS:     Timo Kreuzer (timo.kreuzer@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include "tsc.h"
#include "apicp.h"
#define NDEBUG
#include <debug.h>

LARGE_INTEGER HalpCpuClockFrequency = {{INITIAL_STALL_COUNT * 1000000}};

UCHAR TscCalibrationPhase;
ULONG64 TscCalibrationArray[NUM_SAMPLES];
ULONG HalpApicTimerFrequency;

#define RTC_MODE 6 /* Mode 6 is 1024 Hz */
#define SAMPLE_FREQUENCY ((32768 << 1) >> RTC_MODE)

/* PRIVATE FUNCTIONS *********************************************************/

#ifdef _M_AMD64
/* Use the free-running PM timer so a delayed sample still measures the
 * actual time elapsed. The low 24 bits are common to both timer widths. */
CODE_SEG("INIT")
static BOOLEAN
HalpCalibrateTscFromPmTimer(VOID)
{
    const ULONG Frequency = 3579545;
    ULONG Port = HalpFixedAcpiDescTable.pm_tmr_blk_io_port;
    ULONG First, Delta, Poll;
    ULONG64 Start, End, Before;

    if (!Port || Port > MAXUSHORT || HalpFixedAcpiDescTable.pm_tmr_len != 4)
        return FALSE;

    for (Poll = 0; Poll < 16; ++Poll)
    {
        Before = __rdtsc();
        First = __indword((USHORT)Port);
        Start = __rdtsc();
        if (Start - Before <= 100000)
            break;
    }
    if (Poll == 16)
        return FALSE;

    for (Poll = 0; Poll < 1000000; ++Poll)
    {
        Before = __rdtsc();
        Delta = (__indword((USHORT)Port) - First) & 0xFFFFFF;
        End = __rdtsc();
        if (Delta < Frequency / 25 || End - Before > 100000)
            continue;
        if (Delta > Frequency / 2 || End - Start < 100000 || End - Start > 5000000000ULL)
            return FALSE;

        HalpCpuClockFrequency.QuadPart = ((End - Start) * Frequency + Delta / 2) / Delta;
        return HalpCpuClockFrequency.QuadPart >= 10000000 &&
               HalpCpuClockFrequency.QuadPart <= 10000000000LL;
    }
    return FALSE;
}
#endif

/* The local timer is masked during calibration. Measure its divided
 * frequency against the calibrated TSC without changing the TSC epoch. */
CODE_SEG("INIT")
static VOID
HalpCalibrateApicTimer(VOID)
{
    ULONG64 Start, Elapsed, Frequency = HalpCpuClockFrequency.QuadPart;
    ULONG First, Last, Attempt;

    ApicWrite(APIC_TDCR, TIMER_DV_DivideBy16);
    ApicWrite(APIC_TICR, MAXULONG);
    for (Attempt = 0; Attempt < 8; ++Attempt)
    {
        Start = __rdtsc();
        First = ApicRead(APIC_TCCR);
        if (__rdtsc() - Start > Frequency / 10000)
            continue;

        while (__rdtsc() - Start < Frequency / 25)
            YieldProcessor();

        Elapsed = __rdtsc() - Start;
        Last = ApicRead(APIC_TCCR);
        if (__rdtsc() - Start - Elapsed > Frequency / 10000)
            continue;

        if (!Last || First <= Last || Elapsed > Frequency)
            break;
        Frequency = ((First - Last) * Frequency + Elapsed / 2) / Elapsed;
        if (Frequency >= 100000 && Frequency <= 1000000000)
            HalpApicTimerFrequency = (ULONG)Frequency;
        break;
    }
    ApicWrite(APIC_TICR, 0);
}

static
ULONG64
DoLinearRegression(
    ULONG XMax,
    ULONG64 *ArrayY)
{
    ULONG X, SumXX;
    ULONG64 SumXY;

    /* Calculate the sum of the squares of X */
    SumXX = (XMax * (XMax + 1) * (2*XMax + 1)) / 6;

    /* Calculate the sum of the differences to the first value
       weighted by x */
    for (SumXY = 0, X = 1; X <= XMax; X++)
    {
         SumXY += X * (ArrayY[X] - ArrayY[0]);
    }

    /* Account for sample frequency */
    SumXY *= SAMPLE_FREQUENCY;

    /* Return the quotient of the sums */
    return (SumXY + (SumXX/2)) / SumXX;
}

VOID
NTAPI
HalpInitializeTsc(VOID)
{
    ULONG_PTR Flags;
    PVOID PreviousHandler;
    UCHAR RegisterA, RegisterB;

    /* Check if the CPU supports RDTSC */
    if (!(KeGetCurrentPrcb()->FeatureBits & KF_RDTSC))
    {
        KeBugCheck(HAL_INITIALIZATION_FAILED);
    }

    /* Save flags and disable interrupts */
    Flags = __readeflags();
    _disable();

#ifdef _M_AMD64
    if (HalpCalibrateTscFromPmTimer())
    {
        __writeeflags(Flags);
        return;
    }
#endif

    /* Fall back to RTC calibration. */
    RegisterB = HalpReadCmos(RTC_REGISTER_B);
    HalpWriteCmos(RTC_REGISTER_B, RegisterB | RTC_REG_B_PI);

    /* Modify register A to RTC_MODE to get SAMPLE_FREQUENCY */
    RegisterA = HalpReadCmos(RTC_REGISTER_A);
    RegisterA = (RegisterA & 0xF0) | RTC_MODE;
    HalpWriteCmos(RTC_REGISTER_A, RegisterA);

    /* Save old IDT entry */
    PreviousHandler = KeQueryInterruptHandler(APIC_CLOCK_VECTOR);

    /* Set the calibration ISR */
    KeRegisterInterruptHandler(APIC_CLOCK_VECTOR, TscCalibrationISR);

    /* Regression uses deltas from the first sample. Resetting just the
     * BSP's TSC would skew performance counters after thread migration. */
    HalEnableSystemInterrupt(APIC_CLOCK_VECTOR, CLOCK_LEVEL, Latched);

    /* Read register C, so that the next interrupt can happen */
    HalpReadCmos(RTC_REGISTER_C);

    /* Wait for completion */
    _enable();
    while (TscCalibrationPhase < NUM_SAMPLES) _ReadWriteBarrier();
    _disable();

    /* Disable the periodic interrupt in the CMOS */
    HalpWriteCmos(RTC_REGISTER_B, RegisterB & ~RTC_REG_B_PI);

    /* Disable the timer interrupt */
    HalDisableSystemInterrupt(APIC_CLOCK_VECTOR, CLOCK_LEVEL);

    /* Restore the previous handler */
    KeRegisterInterruptHandler(APIC_CLOCK_VECTOR, PreviousHandler);

    /* Calculate an average, using simplified linear regression */
    HalpCpuClockFrequency.QuadPart = DoLinearRegression(NUM_SAMPLES - 1,
                                                        TscCalibrationArray);

    /* Restore flags */
    __writeeflags(Flags);

}

CODE_SEG("INIT")
VOID
NTAPI
HalpCalibrateStallExecution(VOID)
{
    HalpInitializeTsc();
    HalpCalibrateApicTimer();

    KeGetPcr()->StallScaleFactor = (ULONG)((HalpCpuClockFrequency.QuadPart + 999999) / 1000000);
}

/* PUBLIC FUNCTIONS ***********************************************************/

LARGE_INTEGER
NTAPI
KeQueryPerformanceCounter(
    OUT PLARGE_INTEGER PerformanceFrequency OPTIONAL)
{
    LARGE_INTEGER Result;

    /* Make sure it's calibrated */
    ASSERT(HalpCpuClockFrequency.QuadPart != 0);

    /* Does the caller want the frequency? */
    if (PerformanceFrequency)
    {
        /* Return tsc frequency */
        *PerformanceFrequency = HalpCpuClockFrequency;
    }

    /* Return the current value */
    Result.QuadPart = __rdtsc();
    return Result;
}

VOID
NTAPI
KeStallExecutionProcessor(ULONG MicroSeconds)
{
    ULONG64 StartTime, Cycles;

    /* Get the initial time */
    StartTime = __rdtsc();

    /* Widen before multiplying and tolerate a TSC wrap. */
    Cycles = (ULONG64)KeGetPcr()->StallScaleFactor * MicroSeconds;
    while (__rdtsc() - StartTime < Cycles)
        YieldProcessor();
}

VOID
NTAPI
HalCalibratePerformanceCounter(
    IN volatile PLONG Count,
    IN ULONGLONG NewCount)
{
    UNIMPLEMENTED;
    ASSERT(FALSE);
}

