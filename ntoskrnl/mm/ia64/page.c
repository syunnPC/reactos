/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 page translations and access faults
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>
#include <mm/ARM3/miarm.h>

BOOLEAN
MiIa64TranslateAddress(
    _In_ PVOID Address,
    _Out_opt_ PULONG64 PhysicalAddress)
{
    MMPTE Pte;

    /* The translation miss handler synthesizes region 5 and 6 entries. */
    if (MI_IS_PHYSICAL_ADDRESS(Address))
    {
        if (PhysicalAddress)
            *PhysicalAddress = (ULONG_PTR)Address & MI_REGION_OFFSET_MASK;
        return TRUE;
    }

    if (!MiIsPdeForAddressValid(Address))
        return FALSE;
    Pte = *MiAddressToPte(Address);
    if (!Pte.u.Hard.Valid)
        return FALSE;

    if (PhysicalAddress)
        *PhysicalAddress = (Pte.u.Long & PTE_FRAME_MASK) | BYTE_OFFSET(Address);
    return TRUE;
}

VOID
MiIa64WritePte(
    _Inout_ PMMPTE PointerPte,
    _In_ MMPTE Pte)
{
    MMPTE OldPte;
    PVOID Address;

    if (!MI_IS_PAGE_TABLE_ADDRESS(PointerPte))
    {
        /* Prototype PTEs in pool have no corresponding TLB entry. */
        *PointerPte = Pte;
        return;
    }

    Address = MiPteToAddress(PointerPte);
    OldPte = *PointerPte;

    /* Publish page contents before the physical walker can see the PTE. */
    KeMemoryBarrier();
    *(volatile ULONG_PTR *)PointerPte = Pte.u.Long;
    if (OldPte.u.Hard.Valid)
    {
        KeMemoryBarrier();
        if (MI_IS_PAGE_TABLE_ADDRESS(Address))
            KeFlushCurrentTb();
        else
            KeInvalidateTlbEntry(Address);
    }

    if (Pte.u.Hard.Valid && MI_IS_PAGE_EXECUTABLE(&Pte) &&
        (!OldPte.u.Hard.Valid || !MI_IS_PAGE_EXECUTABLE(&OldPte) || PFN_FROM_PTE(&Pte) != PFN_FROM_PTE(&OldPte)))
        KeSweepICache(Address, PAGE_SIZE);
}

VOID
MiIa64UnmapPages(
    _Inout_ PMMPTE FirstPte,
    _In_ ULONG_PTR Count)
{
    /* The physical walker must see the cleared entries before the purge. */
    RtlZeroMemory(FirstPte, Count * sizeof(MMPTE));
    KeMemoryBarrier();
    if (Count == 1)
        KeInvalidateTlbEntry(MiPteToAddress(FirstPte));
    else
        KeFlushProcessTb();
}

BOOLEAN
MiIa64ResolveAccessFault(
    _In_ PVOID Address,
    _In_ ULONG FaultCode)
{
    PMMPTE PointerPte;
    MMPTE Pte;
    ULONG_PTR Original;

    if (!MiIsPdeForAddressValid(Address))
        return FALSE;
    PointerPte = MiAddressToPte(Address);

    /* A concurrent protection change must be checked again on retry. */
    do
    {
        Original = Pte.u.Long = *(volatile ULONG_PTR *)PointerPte;
        if (!Pte.u.Hard.Valid || (Address < MmSystemRangeStart && Pte.u.Hard.Owner != 3))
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
    } while (InterlockedCompareExchangePte(PointerPte, Pte.u.Long, Original) != Original);

    KeInvalidateTlbEntry(Address);
    return TRUE;
}
