/* SPDX-License-Identifier: MIT */

#pragma once

/* One RNAT word follows each group of 63 backing store registers. */
static inline
ULONG64
RtlpBspOffset(ULONG64 Bsp, LONG Slots)
{
    LONG Index = ((Bsp >> 3) & 63) + Slots;

    if (Index < 0)
        Index -= 62;
    return Bsp + (Slots + Index / 63) * 8;
}

BOOLEAN
RtlpVirtualUnwind(
    ULONG64 ImageBase,
    ULONG64 Pc,
    PRUNTIME_FUNCTION Function,
    PCONTEXT Context,
    PBOOLEAN InFunction,
    PFRAME_POINTERS Frame,
    PKNONVOLATILE_CONTEXT_POINTERS Pointers,
    ULONG64 Low,
    ULONG64 High);

PRUNTIME_FUNCTION
RtlpLookupFunctionEntry(
    ULONG64 ControlPc,
    PULONG64 ImageBase,
    PULONG64 TargetGp,
    PUNWIND_HISTORY_TABLE HistoryTable);
