/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 sequenced list headers
 */

#pragma once

#define IA64_CPUID4_AO (1ULL << 2)

/* Without 16-byte atomics, the region stays fixed. User offsets fit in
 * Header8. Kernel offsets use 50 bits, including four alignment bits. */
static __inline
ULONG
RtlpSListLinkShift(ULONG64 Region)
{
    return 64 - ((Region ? 50 : 43) - 4);
}

static __inline
BOOLEAN
RtlpSListHasAtomicPair(VOID)
{
    ULONG64 Features;
    __asm__ __volatile__("mov %0 = cpuid[%1];;" : "=r" (Features) : "r" (4));
    return (Features & IA64_CPUID4_AO) != 0;
}

static __inline
VOID
RtlpReadSListHeader(
    PSLIST_HEADER Head,
    PSLIST_HEADER Value,
    BOOLEAN AtomicPair)
{
    if (AtomicPair)
    {
        __asm__ __volatile__("ld16.acq %0, ar.csd = [%2];;\n\t"
                             "mov %1 = ar.csd;;"
                             : "=r" (Value->Alignment), "=r" (Value->Region)
                             : "r" (Head) : "memory");
    }
    else
    {
        Value->Alignment = __atomic_load_n(&Head->Alignment, __ATOMIC_ACQUIRE);
        Value->Region = Head->Region;
    }
}

static __inline
BOOLEAN
RtlpUpdateSListHeader(
    PSLIST_HEADER Head,
    const SLIST_HEADER *Old,
    PSLIST_ENTRY Next,
    USHORT Depth,
    BOOLEAN Push,
    BOOLEAN AtomicPair)
{
    SLIST_HEADER New;
    ULONG64 Compare;

    if (AtomicPair)
    {
        /* cmp8xchg16 compares the low word. Advance its sequence on every
         * change so it also identifies the captured high word. */
        New.Header16.Depth = Depth;
        New.Header16.Sequence = Old->Header16.Sequence + 1;
        New.Region = (ULONG_PTR)Next;
        New.Header16.HeaderType = 1;
        New.Header16.Init = 1;
        __asm__ __volatile__("mov ar.ccv = %1;;\n\t"
                             "mov ar.csd = %2;;\n\t"
                             "cmp8xchg16.rel %0 = [%3], %4, ar.csd, ar.ccv;;"
                             : "=r" (Compare)
                             : "r" (Old->Alignment), "r" (New.Region), "r" (Head),
                               "r" (New.Alignment) : "ar.ccv", "memory");
    }
    else
    {
        ULONG Shift = RtlpSListLinkShift(Old->Region);
        /* The pointer participates in the comparison. As for Header8 on
         * AMD64, only re-insertion needs a new sequence number. */
        ULONG64 Sequence = (Old->Alignment >> 16) + Push;

        ASSERT(!Next || ((ULONG_PTR)Next >> 61) == Old->Header8.Region);
        New.Alignment = ((ULONG_PTR)Next >> 4) << Shift;
        New.Alignment |= (Sequence << 16) & ((1ULL << Shift) - 1);
        New.Alignment |= Depth;
        Compare = InterlockedCompareExchange64((PLONG64)&Head->Alignment, New.Alignment, Old->Alignment);
    }

    return Compare == Old->Alignment;
}
