/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ARM64 translation table initialization
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>
#include <mm/ARM3/miarm.h>

C_ASSERT(sizeof(MMPTE) * PTE_PER_PAGE == PAGE_SIZE);
C_ASSERT(PXE_SELFMAP == PXE_BASE + 0x1ED * sizeof(MMPTE));

/* Table entries double as privileged, writable pages in the recursive mapping. */
#define MI_KERNEL_PAGE (PTE_VALID | PTE_ENABLE_CACHE | PTE_WRITE_ALLOWED | PTE_NO_EXECUTE)
#define MI_LOCAL_PAGE  (MI_KERNEL_PAGE | (1ULL << 11))
MMPTE ValidKernelPde = {{MI_KERNEL_PAGE}};
MMPTE ValidKernelPte = {{MI_KERNEL_PAGE}};
MMPTE ValidKernelPdeLocal = {{MI_LOCAL_PAGE}};
MMPTE ValidKernelPteLocal = {{MI_LOCAL_PAGE}};

CODE_SEG("INIT")
NTSTATUS
MiArm64InitializeTranslation(VOID)
{
    static const UCHAR AddressBits[] = {32, 36, 40, 42, 44, 48, 52, 56};
    ULONG64 Tcr = KeArm64ReadRegister(ARM64_TCR_EL1);
    ULONG64 Mair = KeArm64ReadRegister(ARM64_MAIR_EL1);
    ULONG64 Root = KeArm64ReadRegister(ARM64_TTBR1_EL1) & PTE_FRAME_MASK;
    MMPTE SelfMap;
    ULONG Ips;

    /* Both halves use 48-bit addresses and the 4 KB granule. */
    if ((Tcr & 0xC03FC03FULL) != 0x80100010ULL || (Mair & 0xFF00FFFF) != 0x000044FF ||
        (KeArm64ReadRegister(ARM64_TTBR0_EL1) & PTE_FRAME_MASK) != Root)
        return STATUS_INVALID_PARAMETER;

    SelfMap = *(PMMPTE)PXE_SELFMAP;
    if ((SelfMap.u.Long & (PTE_FRAME_MASK | 3)) != (Root | 3) || SelfMap.u.Hard.Owner || SelfMap.u.Hard.NotDirty ||
        !SelfMap.u.Hard.Accessed)
        return STATUS_INVALID_PARAMETER;

    /* The active IPS can be narrower than the processor's physical bus. */
    Ips = (Tcr >> 32) & 7;
    MiMaxPhysicalAddress = (1ULL << min(AddressBits[Ips], 48)) - 1;
    PsGetCurrentProcess()->Pcb.DirectoryTableBase[0] = Root;

    /* Discard the loader identity mappings before allocating user tables. */
    RtlZeroMemory((PVOID)PXE_BASE, PAGE_SIZE / 2);
    KeArm64FlushTbAll();
    return STATUS_SUCCESS;
}

/* Before hyperspace is available, borrow a private, page-aligned image page
 * to clear each table before making it reachable by speculative walkers. */
static DECLSPEC_ALIGN(PAGE_SIZE) UCHAR MiBootTableMapping[PAGE_SIZE];

CODE_SEG("INIT")
VOID
MiArm64InstallBootTable(
    _Inout_ PMMPTE Entry,
    _In_ MMPTE Descriptor)
{
    PMMPTE MappingPte = MiAddressToPte(MiBootTableMapping);
    MMPTE SavedPte = *MappingPte;

    ASSERT(SavedPte.u.Hard.Valid);
    MiArm64WritePte(MappingPte, Descriptor);
    RtlZeroMemory(MiBootTableMapping, PAGE_SIZE);
    MiArm64WritePte(MappingPte, SavedPte);
    MI_WRITE_VALID_PTE(Entry, Descriptor);
}
