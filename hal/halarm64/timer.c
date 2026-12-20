/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Arm Generic Timer and performance counter
 */

#include "hal.h"

#define TIME_UNITS_PER_SECOND 10000000
#define MAX_INCREMENT         100000
#define MIN_INCREMENT         10000

typedef struct _HALP_CLOCK
{
    ULONG64 Deadline;
    ULONG Remainder;
    ULONG Increment;
    BOOLEAN BootProcessor;
} HALP_CLOCK, *PHALP_CLOCK;

static HALP_CLOCK HalpClocks[MAXIMUM_PROCESSORS];
static ULONG HalpRequestedIncrement = MAX_INCREMENT;

static ULONG64
HalpCounter(VOID)
{
    __asm__ volatile("isb" ::: "memory");
    return HALP_READ_SYSREG(cntvct_el0);
}

LARGE_INTEGER
NTAPI
KeQueryPerformanceCounter(PLARGE_INTEGER Frequency)
{
    LARGE_INTEGER Counter;

    if (Frequency)
        Frequency->QuadPart = HALP_READ_SYSREG(cntfrq_el0);
    Counter.QuadPart = HalpCounter();
    return Counter;
}

VOID
NTAPI
KeStallExecutionProcessor(ULONG MicroSeconds)
{
    ULONG64 Frequency = HALP_READ_SYSREG(cntfrq_el0);
    ULONG64 Ticks = (Frequency * MicroSeconds + 999999) / 1000000;
    ULONG64 Start = HalpCounter();

    while (HalpCounter() - Start < Ticks)
        __asm__ volatile("yield");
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
HalpProgramTimer(PHALP_CLOCK Clock)
{
    ULONG64 Delta;

    /* KeUpdateRunTime charges a full tick. Only the BSP accumulates partial ticks. */
    Clock->Increment = Clock->BootProcessor ?
                       __atomic_load_n(&HalpRequestedIncrement, __ATOMIC_ACQUIRE) : MAX_INCREMENT;

    /* Carry fractional cycles forward and keep deadlines independent of ISR latency. */
    Delta = HALP_READ_SYSREG(cntfrq_el0) * Clock->Increment + Clock->Remainder;
    Clock->Remainder = Delta % TIME_UNITS_PER_SECOND;
    Clock->Deadline += Delta / TIME_UNITS_PER_SECOND;
    HALP_WRITE_SYSREG(cntv_cval_el0, Clock->Deadline);
    __asm__ volatile("isb" ::: "memory");
}

VOID
HalpStartClock(ULONG Processor)
{
    PHALP_CLOCK Clock = &HalpClocks[Processor];

    if (!Processor)
        KeSetTimeIncrement(MAX_INCREMENT, MIN_INCREMENT);
    KeGetPcr()->HalReserved[1] = Clock;
    Clock->BootProcessor = Processor == 0;
    HalpEnableTimer();
    Clock->Deadline = HalpCounter();
    HalpProgramTimer(Clock);
    HALP_WRITE_SYSREG(cntv_ctl_el0, 1);
    __asm__ volatile("isb" ::: "memory");
}

VOID
HalpClockInterrupt(PKTRAP_FRAME TrapFrame, KIRQL OldIrql)
{
    PHALP_CLOCK Clock = KeGetPcr()->HalReserved[1];
    ULONG Increment = Clock->Increment;

    HalpProgramTimer(Clock);
    if (Clock->BootProcessor)
        KeUpdateSystemTime(TrapFrame, Increment, OldIrql);
    else
        KeUpdateRunTime(TrapFrame, OldIrql);
}

static ULONG HalpProfileInterval = 78125;

ULONG_PTR
NTAPI
HalSetProfileInterval(ULONG_PTR Interval)
{
    if (!HalpPlatform.ProfileId)
        return 0;

    Interval = min(max(Interval, 1000), TIME_UNITS_PER_SECOND);
    __atomic_store_n(&HalpProfileInterval, Interval, __ATOMIC_RELEASE);
    return Interval;
}

static VOID
HalpArmProfileTimer(VOID)
{
    ULONG64 Frequency = HALP_READ_SYSREG(cntfrq_el0);
    ULONG Interval = __atomic_load_n(&HalpProfileInterval, __ATOMIC_ACQUIRE);
    ULONG64 Period = (Interval * Frequency + TIME_UNITS_PER_SECOND - 1) / TIME_UNITS_PER_SECOND;

    HALP_WRITE_SYSREG(cntp_cval_el0, HALP_READ_SYSREG(cntpct_el0) + Period);
    __asm__ volatile("isb" ::: "memory");
}

VOID
NTAPI
HalStartProfileInterrupt(KPROFILE_SOURCE Source)
{
    if (Source != ProfileTime || !HalpPlatform.ProfileId)
        return;

    HalpArmProfileTimer();
    HALP_WRITE_SYSREG(cntp_ctl_el0, 1);
    __asm__ volatile("isb" ::: "memory");
}

VOID
NTAPI
HalStopProfileInterrupt(KPROFILE_SOURCE Source)
{
    if (Source != ProfileTime || !HalpPlatform.ProfileId)
        return;

    HALP_WRITE_SYSREG(cntp_ctl_el0, 0);
    __asm__ volatile("isb" ::: "memory");
}

VOID
HalpProfileInterrupt(PKTRAP_FRAME TrapFrame)
{
    if (HALP_READ_SYSREG(cntp_ctl_el0) & 1)
    {
        HalpArmProfileTimer();
        KeProfileInterruptWithSource(TrapFrame, ProfileTime);
    }
}
