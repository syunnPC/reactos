/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ARM64 translation table operations
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>
#include <mm/ARM3/miarm.h>

/* Descriptor type, AttrIndx, NS, SH and output address. */
#define MI_ARM64_MAPPING_MASK (PTE_FRAME_MASK | 0x33EULL)

/* Level is the number of remaining table walks, zero for a 4 KB page. */
BOOLEAN
MiArm64TranslateAddress(
    _In_ PVOID Address,
    _Out_opt_ PULONG64 PhysicalAddress,
    _Out_opt_ PULONG Level)
{
    MMPTE Entry;
    ULONG Shift;
    ULONG64 Mask;

    if ((ULONG_PTR)Address > 0x00007FFFFFFFFFFFULL && (ULONG_PTR)Address < MI_REAL_SYSTEM_RANGE_START)
        return FALSE;

    Entry = *MiAddressToPxe(Address);
    if ((Entry.u.Long & 3) != 3)
        return FALSE;

    Entry = *MiAddressToPpe(Address);
    if (!Entry.u.Hard.Valid)
        return FALSE;
    Shift = PPI_SHIFT;
    if (!MI_IS_PAGE_LARGE(&Entry))
    {
        Entry = *MiAddressToPde(Address);
        if (!Entry.u.Hard.Valid)
            return FALSE;
        Shift = PDI_SHIFT;
        if (!MI_IS_PAGE_LARGE(&Entry))
        {
            Entry = *MiAddressToPte(Address);
            if ((Entry.u.Long & 3) != 3)
                return FALSE;
            Shift = PTI_SHIFT;
        }
    }

    Mask = (1ULL << Shift) - 1;
    if (PhysicalAddress)
        *PhysicalAddress = (Entry.u.Long & PTE_FRAME_MASK & ~Mask) | ((ULONG_PTR)Address & Mask);
    if (Level)
        *Level = (Shift - PTI_SHIFT) / 9;
    return TRUE;
}

static
VOID
MiArm64InvalidateMapping(
    _In_ PVOID Address)
{
    /* A non-leaf descriptor also covers translations of its descendants. */
    if (MI_IS_PAGE_TABLE_ADDRESS(Address))
        KeArm64FlushTbAll();
    else
        KeInvalidateTlbEntry(Address);
}

VOID
MiArm64WritePte(
    _Inout_ PMMPTE PointerPte,
    _In_ MMPTE Pte)
{
    MMPTE OldPte;
    PVOID Address;

    /* Prototype PTEs live in pool and are not hardware descriptors. */
    if (!MI_IS_PAGE_TABLE_ADDRESS(PointerPte))
    {
        *PointerPte = Pte;
        return;
    }

    OldPte = *PointerPte;
    Address = MiPteToAddress(PointerPte);
    if (OldPte.u.Hard.Valid && Pte.u.Hard.Valid && ((OldPte.u.Long ^ Pte.u.Long) & MI_ARM64_MAPPING_MASK))
    {
        /* Break before make when replacing the frame or memory attributes. */
        if (OldPte.u.Hard.CacheType != Pte.u.Hard.CacheType && OldPte.u.Hard.CacheType == MI_CACHE_TYPE_CACHED)
            KeArm64SweepDcacheRange(Address, PAGE_SIZE);
        *(volatile ULONG64 *)PointerPte = 0;
        MiArm64InvalidateMapping(Address);
        OldPte.u.Long = 0;
    }

    /* Make page contents visible before a walker can follow the descriptor. */
    __asm__ __volatile__("dmb ishst" ::: "memory");
    *(volatile ULONG64 *)PointerPte = Pte.u.Long;
    if (OldPte.u.Hard.Valid)
    {
        MiArm64InvalidateMapping(Address);
    }
    else
    {
        __asm__ __volatile__("dsb ishst\n\tisb" ::: "memory");
    }

    if (Pte.u.Hard.Valid && Pte.u.Hard.Accessed && MI_IS_PAGE_EXECUTABLE(&Pte) &&
        (!OldPte.u.Hard.Valid || !MI_IS_PAGE_EXECUTABLE(&OldPte)))
        KeSweepICache(Address, PAGE_SIZE);
}

/* Retire temporary mappings before their frames can be reused. */
VOID
MiArm64UnmapPages(
    _Inout_ PMMPTE FirstPte,
    _In_ ULONG_PTR Count)
{
    ULONG_PTR Index;
    volatile ULONG64 *Entries = (volatile ULONG64 *)FirstPte;

    ASSERT(Count != 0);
    for (Index = 0; Index < Count; Index++)
        Entries[Index] = 0;

    if (Count == 1)
        KeInvalidateTlbEntry(MiPteToAddress(FirstPte));
    else
        KeArm64FlushTbAll();
}

/* A permission fault may race another processor updating the same descriptor. */
BOOLEAN
MiArm64ResolveAccessFault(
    _In_ PVOID Address,
    _In_ ULONG FaultCode)
{
    PMMPTE PointerPte;
    MMPTE Pte, Original;

    if (!MiIsPdeForAddressValid(Address))
        return FALSE;
    PointerPte = MiAddressToPte(Address);
    do
    {
        Original = Pte = *PointerPte;
        if (!Pte.u.Hard.Valid || (Address < MmSystemRangeStart && !Pte.u.Hard.Owner))
            return FALSE;
        if (MI_IS_INSTRUCTION_FETCH(FaultCode) && !MI_IS_PAGE_EXECUTABLE(&Pte))
            return FALSE;
        if (MI_IS_WRITE_ACCESS(FaultCode))
        {
            if (!MI_IS_PAGE_WRITEABLE(&Pte) || MI_IS_PAGE_COPY_ON_WRITE(&Pte))
                return FALSE;
            MI_MAKE_DIRTY_PAGE(&Pte);
        }
        MI_MAKE_ACCESSED_PAGE(&Pte);
    } while (InterlockedCompareExchangePte(PointerPte, Pte.u.Long, Original.u.Long) != Original.u.Long);

    KeInvalidateTlbEntry(Address);
    return TRUE;
}
