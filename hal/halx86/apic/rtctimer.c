/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GNU GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/apic/rtctimer.c
 * PURPOSE:         HAL APIC Management and Control Code
 * PROGRAMMERS:     Timo Kreuzer (timo.kreuzer@reactos.org)
 * REFERENCES:      https://wiki.osdev.org/RTC
 *                  https://forum.osdev.org/viewtopic.php?f=13&t=20825&start=0
 *                  https://web.archive.org/web/20240119203005/http://www.bioscentral.com/misc/cmosmap.htm
 */

/* INCLUDES *******************************************************************/

#include <hal.h>
#include "apicp.h"
#include "tsc.h"
#include <smp.h>
#define NDEBUG
#include <debug.h>

#define CLOCK_MIN_RATE 6    /* 1024 Hz */
#define CLOCK_MAX_RATE 10   /* 64 Hz */
#define CLOCK_TICK 156250   /* 100 ns units */
#define MSR_TSC_DEADLINE 0x6E0

typedef struct DECLSPEC_CACHEALIGN _HALP_CLOCK
{
    ULONG64 Deadline;
    ULONG64 Period;
    ULONG Fraction;
    ULONG RunTime;
    UCHAR Rate;
    BOOLEAN UseDeadline;
    BOOLEAN StableTsc;
} HALP_CLOCK, *PHALP_CLOCK;

static HALP_CLOCK HalpClocks[MAXIMUM_PROCESSORS];
static volatile UCHAR HalpRequestedRate = CLOCK_MAX_RATE;

/* RTC rate codes also describe the local clock periods. Carry 1/128 of a
 * 100 ns unit so all supported periods, including profiling, are exact. */
static ULONG
HalpClockPeriod(UCHAR Rate)
{
    return (CLOCK_TICK * 128) >> (CLOCK_MAX_RATE - Rate);
}

static UCHAR
HalpGetClockRate(VOID)
{
    UCHAR Rate = HalpRequestedRate;
    ULONG Interval = HalpProfileInterval;
    UCHAR Limit = HalpApicTimerFrequency ? 2 : CLOCK_MIN_RATE;

    if (Interval)
    {
        while (Rate > Limit && HalpClockPeriod(Rate) > Interval * 128)
            --Rate;
    }
    return Rate;
}

static VOID
HalpSetRtcRate(UCHAR Rate)
{
    UCHAR RegisterA;

    HalpAcquireCmosSpinLock();
    RegisterA = HalpReadCmos(RTC_REGISTER_A);
    HalpWriteCmos(RTC_REGISTER_A, (RegisterA & 0xF0) | Rate);
    HalpReleaseCmosSpinLock();
}

static VOID
HalpProgramClock(PHALP_CLOCK Clock, UCHAR Rate)
{
    ULONG Frequency = 32768 >> (Rate - 1);

    Clock->Rate = Rate;
    Clock->Period = (HalpCpuClockFrequency.QuadPart + Frequency / 2) / Frequency;
    if (!Clock->UseDeadline)
        ApicWrite(APIC_TICR, (HalpApicTimerFrequency + Frequency / 2) / Frequency);
}

CODE_SEG("INIT")
VOID
NTAPI
ApicInitializeTimer(ULONG Cpu)
{
    PHALP_CLOCK Clock = &HalpClocks[Cpu];
    LVT_REGISTER Lvt = {0};
    int Info[4];

    __cpuid(Info, 0x80000000);
    if ((ULONG)Info[0] >= 0x80000007)
    {
        __cpuid(Info, 0x80000007);
        Clock->StableTsc = !!(Info[3] & (1 << 8));
    }

    __cpuid(Info, 1);
    Clock->UseDeadline = Clock->StableTsc && (Info[2] & (1 << 24));
    /* A virtual TSC can keep running while the vCPU is descheduled. */
    if (Info[2] & (1U << 31))
        Clock->StableTsc = TRUE;

    Lvt.Vector = APIC_CLOCK_VECTOR;
    Lvt.TimerMode = Clock->UseDeadline ? 2 : 1;
    ApicWrite(APIC_TDCR, TIMER_DV_DivideBy16);
    ApicWrite(APIC_TMRLVTR, Lvt.Long);
    HalpProgramClock(Clock, HalpGetClockRate());
    Clock->Deadline = __rdtsc() + Clock->Period;
    if (Clock->UseDeadline)
    {
        /* Order the xAPIC MMIO mode change before writing the deadline. */
        KeMemoryBarrier();
        __writemsr(MSR_TSC_DEADLINE, Clock->Deadline);
    }
}

CODE_SEG("INIT")
VOID
NTAPI
HalpInitializeClock(VOID)
{
    ULONG_PTR Flags = __readeflags();
    UCHAR RegisterB;

    _disable();
    KeSetTimeIncrement(CLOCK_TICK, HalpClockPeriod(CLOCK_MIN_RATE) / 128);

    HalpAcquireCmosSpinLock();
    RegisterB = HalpReadCmos(RTC_REGISTER_B);
    if (HalpApicTimerFrequency)
        RegisterB &= ~RTC_REG_B_PI;
    else
        RegisterB |= RTC_REG_B_PI;
    HalpWriteCmos(RTC_REGISTER_B, RegisterB);
    HalpReadCmos(RTC_REGISTER_C);
    HalpReleaseCmosSpinLock();

    if (HalpApicTimerFrequency)
    {
        ApicInitializeTimer(0);
        DPRINT1("APIC timer: %lu Hz, TSC %I64d Hz, %s\n",
                HalpApicTimerFrequency, HalpCpuClockFrequency.QuadPart,
                HalpClocks[0].UseDeadline ? "TSC deadline" : "periodic");
    }
    else
    {
        HalpClocks[0].Rate = CLOCK_MAX_RATE;
        HalpSetRtcRate(CLOCK_MAX_RATE);
        HalEnableSystemInterrupt(APIC_CLOCK_VECTOR, CLOCK_LEVEL, Latched);
        HalpReadCmos(RTC_REGISTER_C);
        DPRINT1("Clock initialized using RTC\n");
    }
    __writeeflags(Flags);
}

static ULONG
HalpAdvanceLocalClock(PHALP_CLOCK Clock, UCHAR Rate)
{
    ULONG64 Now, Missed;
    ULONG Periods = 1;

    if (Clock->StableTsc)
    {
        Now = __rdtsc();
        /* Coalesced interrupts count as elapsed periods. Bound catch-up to
         * one second after a debugger stop or a suspended virtual machine. */
        if ((LONG64)(Now - Clock->Deadline) >= (LONG64)Clock->Period)
        {
            Missed = (Now - Clock->Deadline) / Clock->Period;
            Periods += (ULONG)min(Missed, (32768U >> (Clock->Rate - 1)) - 1);
            Clock->Deadline += Missed * Clock->Period;
        }
        else if ((LONG64)(Clock->Deadline - Now) > (LONG64)(Clock->Period / 2))
        {
            /* An already pending periodic interrupt was accounted for. */
            if (Clock->UseDeadline)
                __writemsr(MSR_TSC_DEADLINE, Clock->Deadline);
            return 0;
        }
    }

    /* Charge the completed periods at the old rate on each CPU. */
    if (Rate != Clock->Rate)
        HalpProgramClock(Clock, Rate);
    Clock->Deadline += Clock->Period;
    if (Clock->UseDeadline)
        __writemsr(MSR_TSC_DEADLINE, Clock->Deadline);

    return Periods;
}

VOID
FASTCALL
HalpClockInterruptHandler(IN PKTRAP_FRAME TrapFrame)
{
    PHALP_CLOCK Clock;
    ULONG Cpu, Increment, Period;
    UCHAR Rate;
    KIRQL Irql;

    KiEnterInterruptTrap(TrapFrame);
#ifdef _M_AMD64
    TrapFrame->ErrorCode = 0xc10c4;
#endif
    if (!HalBeginSystemInterrupt(CLOCK_LEVEL, APIC_CLOCK_VECTOR, &Irql))
    {
#ifdef _M_IX86
        KiEoiHelper(TrapFrame);
#endif
        return;
    }

    Cpu = KeGetCurrentProcessorNumber();
    Clock = &HalpClocks[Cpu];
    Period = HalpClockPeriod(Clock->Rate);
    Rate = HalpGetClockRate();
    if (HalpApicTimerFrequency)
    {
        Period *= HalpAdvanceLocalClock(Clock, Rate);
    }
    else
    {
        HalpReadCmos(RTC_REGISTER_C);
        if (Clock->Rate != Rate)
        {
            HalpSetRtcRate(Rate);
            Clock->Rate = Rate;
        }
    }

    Clock->Fraction += Period;
    Increment = Clock->Fraction / 128;
    Clock->Fraction %= 128;
    if (Increment)
    {
        if (HalpProfileInterval)
            HalpSampleProfile(TrapFrame, Increment);

        /* KeUpdateSystemTime charges runtime only on full kernel ticks.
         * Match that cadence on APs even at high timer resolution. */
        if (Cpu || !HalpApicTimerFrequency)
        {
            Clock->RunTime += Increment;
            while (Clock->RunTime >= CLOCK_TICK)
            {
                Clock->RunTime -= CLOCK_TICK;
                if (Cpu)
                    KeUpdateRunTime(TrapFrame, Irql);
                else
                    HalpBroadcastClockIpi(CLOCK_IPI_VECTOR);
            }
        }

        if (!Cpu)
            KeUpdateSystemTime(TrapFrame, Increment, Irql);
    }

    KiEndInterrupt(Irql, TrapFrame);
}

VOID
FASTCALL
HalpClockIpiHandler(IN PKTRAP_FRAME TrapFrame)
{
    KIRQL Irql;

    /* Enter trap */
    KiEnterInterruptTrap(TrapFrame);
#ifdef _M_AMD64
    /* This is for debugging */
    TrapFrame->ErrorCode = 0xc10c4;
#endif

    /* Start the interrupt */
    if (!HalBeginSystemInterrupt(CLOCK_LEVEL, CLOCK_IPI_VECTOR, &Irql))
    {
        /* Spurious, just end the interrupt */
#ifdef _M_IX86
        KiEoiHelper(TrapFrame);
#endif
        return;
    }

    /* Call the kernel to update runtimes */
    KeUpdateRunTime(TrapFrame, Irql);

    /* End the interrupt */
    KiEndInterrupt(Irql, TrapFrame);
}

ULONG
NTAPI
HalSetTimeIncrement(IN ULONG Increment)
{
    UCHAR Rate;

    for (Rate = CLOCK_MIN_RATE; Rate < CLOCK_MAX_RATE; ++Rate)
    {
        if (HalpClockPeriod(Rate + 1) / 128 > Increment)
            break;
    }

    /* Each local ISR observes the new rate at its next tick boundary. */
    HalpRequestedRate = Rate;
    return HalpClockPeriod(Rate) / 128;
}
