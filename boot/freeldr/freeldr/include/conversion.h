/*
 * PROJECT:         EFI Windows Loader
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            boot/freeldr/freeldr/windows/conversion.c
 * PURPOSE:         Physical <-> Virtual addressing mode conversions (arch-specific)
 * PROGRAMMERS:     Aleksey Bragin (aleksey@reactos.org)
 */

#pragma once

#if defined(_M_IA64)
/* The RR7 direct map starts 4 GiB into the region. Image bases can
 * also be physical preferred addresses before relocation. */
FORCEINLINE
PVOID
VaToPa(PVOID Va)
{
    ULONG_PTR Address = (ULONG_PTR)Va;
    return (Address >= KSEG0_BASE) ? (PVOID)(Address - KSEG0_BASE) : Va;
}

FORCEINLINE
PVOID
PaToVa(PVOID Pa)
{
    return Pa ? (PVOID)(KSEG0_BASE + (ULONG_PTR)Pa) : NULL;
}
#elif !defined(_ZOOM2_)
/* Arch-specific addresses translation implementation */
FORCEINLINE
PVOID
VaToPa(PVOID Va)
{
    return (PVOID)((ULONG_PTR)Va & ~KSEG0_BASE);
}

FORCEINLINE
PVOID
PaToVa(PVOID Pa)
{
    return (PVOID)((ULONG_PTR)Pa | KSEG0_BASE);
}
#else
FORCEINLINE
PVOID
VaToPa(PVOID Va)
{
    return Va;
}

FORCEINLINE
PVOID
PaToVa(PVOID Pa)
{
    return Pa;
}
#endif
