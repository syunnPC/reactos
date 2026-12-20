/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 processor intrinsics
 */

#pragma once

#define IA64_PSR_IC (1ULL << 13)
#define IA64_PSR_I  (1ULL << 14)
#define IA64_PSR_DT (1ULL << 17)
#define IA64_PSR_RT (1ULL << 27)
#define IA64_PSR_CPL (3ULL << 32)
#define IA64_PSR_IT (1ULL << 36)
#define IA64_PSR_SS (1ULL << 40)
#define IA64_PSR_RI (3ULL << 41)
#define IA64_PSR_BN (1ULL << 44)

FORCEINLINE
BOOLEAN
KeDisableInterrupts(VOID)
{
    ULONG64 Psr;

    __asm__ __volatile__("mov %0 = psr;;" : "=r" (Psr) :: "memory");
    _disable();
    return !!(Psr & IA64_PSR_I);
}

FORCEINLINE
VOID
KeRestoreInterrupts(_In_ BOOLEAN Enabled)
{
    if (Enabled)
        _enable();
}

FORCEINLINE
ULONG64
KxQueryProcessorCycleTime(VOID)
{
    ULONG64 Counter;

    __asm__ __volatile__("mov %0 = ar.itc" : "=r" (Counter));
    return Counter;
}

#ifdef __cplusplus
extern "C"
#endif
VOID
NTAPI
KeFlushSingleTb(_In_ PVOID Address, _In_ BOOLEAN AllProcessors);

FORCEINLINE
VOID
KeInvalidateTlbEntry(_In_ PVOID Address)
{
#ifdef CONFIG_SMP
    KeFlushSingleTb(Address, TRUE);
#else
    ULONG_PTR Size = PAGE_SHIFT << 2;

    __asm__ __volatile__("ptc.l %0, %1;; srlz.i;;"
                         :: "r" (Address), "r" (Size) : "memory");
#endif
}

FORCEINLINE
VOID
KeSweepICache(_In_ PVOID Address, _In_ SIZE_T Length)
{
    ULONG_PTR Start = ALIGN_DOWN_BY((ULONG_PTR)Address, 16);

    /* One flush per instruction bundle covers all cache line sizes. */
    for (; Start < (ULONG_PTR)Address + Length; Start += 16)
        __asm__ __volatile__("fc %0;;" :: "r" (Start) : "memory");

    __asm__ __volatile__("sync.i;; srlz.i;;" ::: "memory");
}
