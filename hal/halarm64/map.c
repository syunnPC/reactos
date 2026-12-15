/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Early mappings in the HAL virtual address range
 */

#include "hal.h"

#define HAL_PAGE_COUNT ((MM_HAL_VA_END - MM_HAL_VA_START + 1) >> PAGE_SHIFT)
#define HAL_PTE_FLAGS ((3ULL << 53) | (1 << 10) | (3 << 8) | 3)
#define HAL_DEVICE_ATTRIBUTE (3 << 2)

static UCHAR HalpMappingLock;

static ULONG64
HalpLockMappings(VOID)
{
    ULONG64 Mask = HalpMaskInterrupts();

    while (__atomic_test_and_set(&HalpMappingLock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    return Mask;
}

static VOID
HalpUnlockMappings(ULONG64 Mask)
{
    __atomic_clear(&HalpMappingLock, __ATOMIC_RELEASE);
    HalpRestoreInterrupts(Mask);
}

static volatile ULONG64 *
HalpPte(ULONG_PTR Va)
{
    return (volatile ULONG64 *)(PTE_BASE | ((Va & 0x0000FFFFFFFFF000ULL) >> 9));
}

PVOID
HalpMapPhysical(ULONG64 Address, SIZE_T Bytes, BOOLEAN Device)
{
    volatile ULONG64 *Pte = HalpPte(MM_HAL_VA_START);
    ULONG Index, Count, Free = 0;
    ULONG_PTR Va;
    ULONG64 Entry, Mask;

    if (!Bytes || Address >= (1ULL << 48) || Bytes > (1ULL << 48) - Address || Bytes > HAL_PAGE_COUNT * PAGE_SIZE)
    {
        return NULL;
    }

    Count = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PVOID)Address, Bytes);
    Mask = HalpLockMappings();
    for (Index = 0; Index < HAL_PAGE_COUNT; Index++)
    {
        Free = Pte[Index] ? 0 : Free + 1;
        if (Free == Count)
        {
            Index -= Count - 1;
            Va = MM_HAL_VA_START + Index * PAGE_SIZE;
            Entry = (Address & ~(PAGE_SIZE - 1ULL)) | HAL_PTE_FLAGS;
            if (Device)
                Entry |= HAL_DEVICE_ATTRIBUTE;
            while (Count--)
            {
                Pte[Index++] = Entry;
                Entry += PAGE_SIZE;
            }
            __asm__ volatile("dsb ishst; isb" ::: "memory");
            HalpUnlockMappings(Mask);
            return (PVOID)(Va + BYTE_OFFSET(Address));
        }
    }
    HalpUnlockMappings(Mask);
    return NULL;
}

VOID
HalpUnmapPhysical(PVOID Base, SIZE_T Bytes)
{
    volatile ULONG64 *Pte = HalpPte((ULONG_PTR)Base);
    ULONG Count = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Base, Bytes);
    ULONG64 Page = ((ULONG_PTR)Base >> PAGE_SHIFT) & 0xFFFFFFFFFFFULL;
    ULONG64 Mask = HalpLockMappings();
    ULONG Index;

    for (Index = 0; Index < Count; Index++)
        Pte[Index] = 0;
    __asm__ volatile("dsb ishst" ::: "memory");
    for (Index = 0; Index < Count; Index++)
        __asm__ volatile("tlbi vaae1is, %0" :: "r"(Page + Index) : "memory");
    __asm__ volatile("dsb ish; isb" ::: "memory");
    HalpUnlockMappings(Mask);
}
