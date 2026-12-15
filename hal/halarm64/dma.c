/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Cache maintenance for bus-master DMA
 */

#include "hal.h"

static ULONG
HalpDmaCacheAlignment(VOID)
{
    ULONG Granule = (HALP_READ_SYSREG(ctr_el0) >> 24) & 15;
    return max(KeGetRecommendedSharedDataAlignment(), Granule ? 4UL << Granule : 2048);
}

static VOID
HalpDmaSynchronize(PUCHAR Address, ULONG Length, BOOLEAN WriteToDevice, BOOLEAN Complete)
{
    ULONG Line = 4 << ((HALP_READ_SYSREG(ctr_el0) >> 16) & 15);
    ULONG_PTR Start = ALIGN_DOWN_BY((ULONG_PTR)Address, Line);
    ULONG_PTR End = (ULONG_PTR)Address + Length;

    if (Complete)
        KeFlushWriteBuffer();
    if (Complete && WriteToDevice)
        return;

    for (; Start < End; Start += Line)
    {
        if (WriteToDevice)
            __asm__ volatile("dc cvac, %0" :: "r"(Start) : "memory");
        else if (Complete)
            __asm__ volatile("dc ivac, %0" :: "r"(Start) : "memory");
        else
            __asm__ volatile("dc civac, %0" :: "r"(Start) : "memory");
    }
    KeFlushWriteBuffer();
}

#include "../common/dma.inc"
