/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 memory management
 */

#pragma once

#define _MI_PAGING_LEVELS 4
#define _MI_HAS_NO_EXECUTE 1
#define MI_USER_PROBE_ADDRESS          ((ULONG_PTR)MI_HIGHEST_USER_ADDRESS + 1)
#define MI_DEFAULT_SYSTEM_RANGE_START  ((PVOID)IA64_EFI_RUNTIME_BASE)
#define MI_PHYSICAL_ADDRESS_BITS       50
#define MI_REGION_OFFSET_MASK          ((1ULL << MI_PHYSICAL_ADDRESS_BITS) - 1)
#define MI_IA64_PFN_COUNT              (1ULL << (MI_PHYSICAL_ADDRESS_BITS - PAGE_SHIFT))
#define MI_IA64_UNCACHED_BASE          (5ULL << 61)
#define MI_IA64_CACHED_BASE            (6ULL << 61)
#define PTE_FRAME_MASK                 (MI_REGION_OFFSET_MASK & ~(PAGE_SIZE - 1))
#define PTE_VALID                      0x001ULL
#define PTE_ACCESSED                   0x020ULL
#define PTE_DIRTY                      0x040ULL
#define PTE_EXECUTE                    0x200ULL
#define PTE_READWRITE                  0x400ULL
#define MI_BOOT_DATA (PTE_VALID | PTE_ACCESSED | PTE_DIRTY | PTE_READWRITE)

#define PTE_ENABLE_CACHE               PTE_ACCESSED
#define PTE_DISABLE_CACHE              (PTE_ACCESSED | 0x010ULL)
#define PTE_WRITECOMBINED_CACHE        (PTE_ACCESSED | 0x018ULL)
#define PTE_READONLY                   0ULL
#define PTE_EXECUTE_READ               PTE_EXECUTE
#define PTE_WRITECOPY                  0x1000ULL
#define PTE_EXECUTE_READWRITE          (PTE_EXECUTE | PTE_READWRITE)
#define PTE_EXECUTE_WRITECOPY          (PTE_EXECUTE | PTE_WRITECOPY)
#define PTE_PROTOTYPE                  0x400ULL
#define MM_PTE_SOFTWARE_PROTECTION_BITS 1
#define MM_EMPTY_PTE_LIST              0xffffffffULL
#define MM_EMPTY_LIST                  ((ULONG_PTR)-1)
#define MM_HIGHEST_VAD_ADDRESS         ((PVOID)((ULONG_PTR)MM_HIGHEST_USER_ADDRESS - MM_ALLOCATION_GRANULARITY))
#define SESSION_POOL_LOOKASIDES        21

/* Each 8 KiB table contains 1024 entries. The root index consists of the
 * region number and bits 49:43 of the offset within the region. */
#define PTI_SHIFT PAGE_SHIFT
#define PDI_SHIFT 23
#define PPI_SHIFT 33
#define PXI_SHIFT 43
#define PTE_PER_PAGE 1024
#define PDE_PER_PAGE PTE_PER_PAGE
#define PPE_PER_PAGE PTE_PER_PAGE
#define PXE_PER_PAGE PTE_PER_PAGE
#define PDE_MAPPED_VA (1ULL << PDI_SHIFT)

/* The second root entry of region 7 points back to the root. */
#define MI_SELF_MAP_INDEX ((KREGION_INDEX << 7) + 1ULL)
#define PDE_BASE (PTE_BASE + (MI_SELF_MAP_INDEX << PPI_SHIFT))
#define PPE_BASE (PDE_BASE + (MI_SELF_MAP_INDEX << PDI_SHIFT))
#define PXE_BASE (PPE_BASE + (MI_SELF_MAP_INDEX << PTI_SHIFT))
#define PXE_SELFMAP (PXE_BASE + MI_SELF_MAP_INDEX * sizeof(MMPTE))
#define PTE_TOP (PTE_BASE + (1ULL << PXI_SHIFT) - 1)
#define PDE_TOP (PDE_BASE + (1ULL << PPI_SHIFT) - 1)
#define PPE_TOP (PPE_BASE + (1ULL << PDI_SHIFT) - 1)
#define PXE_TOP (PXE_BASE + PAGE_SIZE - 1)

/* Hyperspace and the session each own a private root entry. */
#define HYPER_SPACE                  (PTE_TOP + 1)
#define HYPER_SPACE_END              (HYPER_SPACE + (1ULL << PXI_SHIFT) - 1)
#define MM_SYSTEM_SPACE_START        (HYPER_SPACE_END + 1)
#define MI_SYSTEM_PTE_BASE           MiAddressToPte(MM_SYSTEM_SPACE_START)
#define MI_SYSTEM_CACHE_WS_START     (KI_USER_SHARED_DATA + PAGE_SIZE)
#define MI_PAGED_POOL_START          ((PVOID)(MM_SYSTEM_SPACE_START + (1ULL << PPI_SHIFT)))
#define MI_DEBUG_MAPPING             ((PVOID)((ULONG_PTR)MI_PAGED_POOL_START - PAGE_SIZE))
#define MI_SESSION_SPACE_END         (MM_SYSTEM_SPACE_START + (2ULL << PXI_SHIFT))
#define MI_SYSTEM_CACHE_START        MI_SESSION_SPACE_END
#define MI_PFN_DATABASE              (MI_SYSTEM_CACHE_START + (1ULL << PXI_SHIFT))
#define MI_SYSTEM_CACHE_END          (MI_PFN_DATABASE - 1)
#define MI_HIGHEST_SYSTEM_ADDRESS    ((PVOID)(KADDRESS_BASE | MI_REGION_OFFSET_MASK))
#define MI_NONPAGED_POOL_END         ((PVOID)((ULONG_PTR)MI_HIGHEST_SYSTEM_ADDRESS - PAGE_SIZE + 1))
#define MI_MAX_ZERO_BITS             (64 - PAGE_SHIFT + 1)
#define MI_MAPPING_RANGE_START       HYPER_SPACE
#define MI_MAPPING_RANGE_END         (MI_MAPPING_RANGE_START + MI_HYPERSPACE_PTES * PAGE_SIZE)
#define MI_DUMMY_PTE                 (MI_MAPPING_RANGE_END + PAGE_SIZE)
#define MI_VAD_BITMAP                (MI_DUMMY_PTE + PAGE_SIZE)
#define MI_WORKING_SET_LIST          (MI_VAD_BITMAP + PAGE_SIZE)

/* Memory sizes */
#define MI_MIN_PAGES_FOR_NONPAGED_POOL_TUNING   ((255 * _1MB) >> PAGE_SHIFT)
#define MI_MIN_PAGES_FOR_SYSPTE_TUNING          ((19 * _1MB) >> PAGE_SHIFT)
#define MI_MIN_PAGES_FOR_SYSPTE_BOOST           ((32 * _1MB) >> PAGE_SHIFT)
#define MI_MIN_PAGES_FOR_SYSPTE_BOOST_BOOST     ((256 * _1MB) >> PAGE_SHIFT)
#define MI_MIN_INIT_PAGED_POOLSIZE              (32 * _1MB)
#define MI_MAX_INIT_NONPAGED_POOL_SIZE          (128ULL * 1024 * 1024 * 1024)
#define MI_MAX_NONPAGED_POOL_SIZE               (128ULL * 1024 * 1024 * 1024)
#define MI_SYSTEM_VIEW_SIZE                     (512 * _1MB)
#define MI_SESSION_VIEW_SIZE                    (512 * _1MB)
#define MI_SESSION_POOL_SIZE                    (64 * _1MB)
#define MI_SESSION_IMAGE_SIZE                   (16 * _1MB)
#define MI_SESSION_WORKING_SET_SIZE             (16 * _1MB)
#define MI_SESSION_SIZE                         (MI_SESSION_VIEW_SIZE + \
                                                 MI_SESSION_POOL_SIZE + \
                                                 MI_SESSION_IMAGE_SIZE + \
                                                 MI_SESSION_WORKING_SET_SIZE)
#define MI_MIN_ALLOCATION_FRAGMENT              PAGE_SIZE
#define MI_ALLOCATION_FRAGMENT                  (64 * _1KB)
#define MI_MAX_ALLOCATION_FRAGMENT              (2  * _1MB)

/* Misc constants */
#define MI_MIN_SECONDARY_COLORS                 8
#define MI_SECONDARY_COLORS                     64
#define MI_MAX_SECONDARY_COLORS                 1024
#define MI_NUMBER_SYSTEM_PTES                   (22000 * 22)
#define MI_MAX_FREE_PAGE_LISTS                  4
#define MI_HYPERSPACE_PTES                      (256 - 1)
#define MI_ZERO_PTES                            (32)

FORCEINLINE
ULONG_PTR
MiIa64TableOffset(_In_ ULONG_PTR Address)
{
    return ((Address & VRN_MASK) >> 11) | (Address & MI_REGION_OFFSET_MASK);
}

FORCEINLINE
PVOID
MiIa64ExpandOffset(_In_ ULONG_PTR Offset)
{
    return (PVOID)(((Offset << 11) & VRN_MASK) | (Offset & MI_REGION_OFFSET_MASK));
}

FORCEINLINE
PVOID
MiIa64EntryToAddress(_In_ PMMPTE Entry, _In_ ULONG Shift)
{
    return MiIa64ExpandOffset((ULONG_PTR)Entry << (Shift - 3));
}

FORCEINLINE
BOOLEAN
MiIa64IsCanonical(_In_ PVOID Address)
{
    return !((ULONG_PTR)Address & ~(VRN_MASK | MI_REGION_OFFSET_MASK));
}

#define MiAddressToPte(x) ((PMMPTE)PTE_BASE + (MiIa64TableOffset((ULONG_PTR)(x)) >> PTI_SHIFT))
#define MiAddressToPde(x) ((PMMPTE)PDE_BASE + (MiIa64TableOffset((ULONG_PTR)(x)) >> PDI_SHIFT))
#define MiAddressToPpe(x) ((PMMPTE)PPE_BASE + (MiIa64TableOffset((ULONG_PTR)(x)) >> PPI_SHIFT))
#define MiAddressToPxe(x) ((PMMPTE)PXE_BASE + (MiIa64TableOffset((ULONG_PTR)(x)) >> PXI_SHIFT))
#define MiPteToAddress(x) MiIa64EntryToAddress((x), PTI_SHIFT)
#define MiPdeToAddress(x) MiIa64EntryToAddress((x), PDI_SHIFT)
#define MiPpeToAddress(x) MiIa64EntryToAddress((x), PPI_SHIFT)
#define MiPxeToAddress(x) MiIa64EntryToAddress((x), PXI_SHIFT)

#define MiAddressToPti(x) ((ULONG)(((ULONG_PTR)(x) >> PTI_SHIFT) & (PTE_PER_PAGE - 1)))
#define MiAddressToPdi(x) ((ULONG)(((ULONG_PTR)(x) >> PDI_SHIFT) & (PDE_PER_PAGE - 1)))
#define MiAddressToPxi(x) ((ULONG)(MiIa64TableOffset((ULONG_PTR)(x)) >> PXI_SHIFT))
#define MiAddressToPteOffset MiAddressToPti
#define MiAddressToPdeOffset MiAddressToPdi
#define MiGetPdeOffset MiAddressToPdi
#define MiPdeToPte(x) ((PMMPTE)MiPteToAddress(x))
#define MiPpeToPte(x) ((PMMPTE)MiPdeToAddress(x))
#define MiPxeToPte(x) ((PMMPTE)MiPpeToAddress(x))
#define MiPteToPde MiAddressToPte
#define MiPteToPpe MiAddressToPde
#define MiPteToPxe MiAddressToPpe
#define MiPdeToPpe MiAddressToPte
#define MiPdeToPxe MiAddressToPde
#define MiIsPteOnPdeBoundary(x) (((ULONG_PTR)(x) & (PAGE_SIZE - 1)) == 0)
#define MiIsPteOnPpeBoundary(x) (((ULONG_PTR)(x) & ((1ULL << PDI_SHIFT) - 1)) == 0)
#define MiIsPteOnPxeBoundary(x) (((ULONG_PTR)(x) & ((1ULL << PPI_SHIFT) - 1)) == 0)

#define PFN_FROM_PTE(x) ((x)->u.Hard.PageFrameNumber)
#define PFN_FROM_PDE PFN_FROM_PTE
#define PFN_FROM_PPE PFN_FROM_PTE
#define PFN_FROM_PXE PFN_FROM_PTE
#define MI_WRITE_VALID_PPE MI_WRITE_VALID_PTE
#define ValidKernelPpe ValidKernelPde
#define MI_MAKE_ACCESSED_PAGE(x) ((x)->u.Hard.Accessed = 1)
#define MI_MAKE_DIRTY_PAGE(x) ((x)->u.Hard.Dirty = 1)
#define MI_MAKE_CLEAN_PAGE(x) ((x)->u.Hard.Dirty = 0)
#define MI_MAKE_OWNER_PAGE(x) ((x)->u.Hard.Owner = 3)
#define MI_MAKE_WRITE_PAGE(x) ((x)->u.Hard.Write = 1)
#define MI_MAKE_READ_ONLY_PAGE(x) ((x)->u.Hard.Write = 0)
#define MI_MAKE_EXECUTABLE_PAGE(x) ((x)->u.Hard.Execute = 1)
#define MI_MAKE_NO_EXECUTE_PAGE(x) ((x)->u.Hard.Execute = 0)
#define MI_MAKE_PTE_CACHED(x) ((x)->u.Hard.Cache = 0)
#define MI_MAKE_PTE_NON_CACHED(x) ((x)->u.Hard.Cache = 4)
#define MI_MAKE_PTE_WRITE_COMBINE(x) ((x)->u.Hard.Cache = 6)
#define MI_IS_PAGE_WRITEABLE(x) ((x)->u.Hard.Write != 0)
#define MI_IS_PAGE_DIRTY(x) ((x)->u.Hard.Dirty != 0)
#define MI_IS_PAGE_EXECUTABLE(x) ((x)->u.Hard.Execute != 0)
#define MI_IS_PAGE_COPY_ON_WRITE(x) ((x)->u.Hard.CopyOnWrite != 0)
#define MI_IS_NOT_PRESENT_FAULT(Code) !BooleanFlagOn(Code, 1)
#define MI_IS_WRITE_ACCESS(Code) BooleanFlagOn(Code, 2)
#define MI_IS_INSTRUCTION_FETCH(Code) BooleanFlagOn(Code, 16)

/* The software walker installs only base-page translations. */
#define MI_IS_PAGE_LARGE(x) FALSE
#define MI_IS_PAGE_GLOBAL(x) FALSE

FORCEINLINE
BOOLEAN
MiIsPdeForAddressValid(_In_ PVOID Address)
{
    return MiIa64IsCanonical(Address) && MiAddressToPxe(Address)->u.Hard.Valid &&
           MiAddressToPpe(Address)->u.Hard.Valid && MiAddressToPde(Address)->u.Hard.Valid;
}

/* Aligned prototype and subsection pointers need 47 offset bits and a region. */
FORCEINLINE
VOID
MI_MAKE_PROTOTYPE_PTE(_Out_ PMMPTE Pte, _In_ PMMPTE Target)
{
    Pte->u.Long = PTE_PROTOTYPE;
    Pte->u.Proto.ProtoAddress = MiIa64TableOffset((ULONG_PTR)Target) >> 3;
}

FORCEINLINE
VOID
MI_MAKE_SUBSECTION_PTE(_Out_ PMMPTE Pte, _In_ PVOID Target)
{
    Pte->u.Long = PTE_PROTOTYPE;
    Pte->u.Subsect.SubsectionAddress = MiIa64TableOffset((ULONG_PTR)Target) >> 3;
}

#define MiProtoPteToPte(x) ((PMMPTE)MiIa64ExpandOffset((ULONG_PTR)(x)->u.Proto.ProtoAddress << 3))
#define MiSubsectionPteToSubsection MiProtoPteToPte

FORCEINLINE
BOOLEAN
MI_IS_MAPPED_PTE(_In_ PMMPTE Pte)
{
    return Pte->u.Hard.Valid || Pte->u.Soft.Prototype || Pte->u.Soft.Transition || Pte->u.Hard.PageFrameNumber;
}

#ifdef __cplusplus
extern "C" {
#endif

ULONG_PTR
NTAPI
MiInitializeBootPageTables(
    _Inout_ PLOADER_PARAMETER_BLOCK LoaderBlock);

BOOLEAN
MiIa64TranslateAddress(
    _In_ PVOID Address,
    _Out_opt_ PULONG64 PhysicalAddress);

VOID
MiIa64WritePte(
    _Inout_ PMMPTE PointerPte,
    _In_ MMPTE Pte);

VOID
MiIa64UnmapPages(
    _Inout_ PMMPTE FirstPte,
    _In_ ULONG_PTR Count);

BOOLEAN
MiIa64ResolveAccessFault(
    _In_ PVOID Address,
    _In_ ULONG FaultCode);

#ifdef __cplusplus
}
#endif
