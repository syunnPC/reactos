/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Cache alignment and ordering for coherent bus-master DMA
 */

#include "hal.h"

static ULONG
HalpDmaCacheAlignment(VOID)
{
    return KeGetRecommendedSharedDataAlignment();
}

static VOID
HalpDmaSynchronize(PUCHAR Address, ULONG Length, BOOLEAN WriteToDevice, BOOLEAN Complete)
{
    /* Order buffer ownership changes against coherent PCI transactions. */
    KeMemoryBarrier();
}

#include "../common/dma.inc"
