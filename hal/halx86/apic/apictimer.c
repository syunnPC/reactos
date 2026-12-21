/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/apic/apictimer.c
 * PURPOSE:         System Profiling
 * PROGRAMMERS:     Timo Kreuzer (timo.kreuzer@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include "apicp.h"
#define NDEBUG
#include <debug.h>

/* A single local timer drives both clock and time profiling. Only the
 * clock ISR programs the timer, including while profiling is stopped. */
static ULONG HalpRequestedProfileInterval = 10000000;
volatile ULONG HalpProfileInterval;

VOID
HalpSampleProfile(
    _In_ PKTRAP_FRAME TrapFrame,
    _In_ ULONG Increment)
{
    static ULONG Elapsed[MAXIMUM_PROCESSORS];
    ULONG Cpu = KeGetCurrentProcessorNumber();
    ULONG Interval = HalpProfileInterval;
    KIRQL OldIrql;

    if (!Interval)
        return;

    Elapsed[Cpu] += Increment;
    if (Elapsed[Cpu] >= Interval)
    {
        Elapsed[Cpu] %= Interval;
        KeRaiseIrql(APIC_PROFILE_LEVEL, &OldIrql);
        KeProfileInterruptWithSource(TrapFrame, ProfileTime);
        KeLowerIrql(OldIrql);
    }
}

VOID
FASTCALL
HalpProfileInterruptHandler(_In_ PKTRAP_FRAME TrapFrame)
{
    /* A profile vector may still be pending at boot. */
    ApicWrite(APIC_EOI, 0);
}

VOID
NTAPI
HalStartProfileInterrupt(IN KPROFILE_SOURCE ProfileSource)
{
    if (ProfileSource == ProfileTime)
        HalpProfileInterval = HalpRequestedProfileInterval;
}

VOID
NTAPI
HalStopProfileInterrupt(IN KPROFILE_SOURCE ProfileSource)
{
    if (ProfileSource == ProfileTime)
        HalpProfileInterval = 0;
}

ULONG_PTR
NTAPI
HalSetProfileInterval(IN ULONG_PTR Interval)
{
    ULONG NewInterval = (ULONG)min(max(Interval, 1000), 10000000);
    ULONG OldInterval = InterlockedExchange((PLONG)&HalpRequestedProfileInterval, NewInterval);

    InterlockedCompareExchange((PLONG)&HalpProfileInterval, NewInterval, OldInterval);
    return NewInterval;
}
