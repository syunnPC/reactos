#ifndef _IA64_MMTYPES_H
#define _IA64_MMTYPES_H

#define PAGE_SIZE                       0x2000
#define PAGE_SHIFT                      13L
#define MM_ALLOCATION_GRANULARITY       0x10000
#define MM_ALLOCATION_GRANULARITY_SHIFT 16L
#define MM_PAGE_FRAME_NUMBER_SIZE       (64 - PAGE_SHIFT)
#define MI_HIGHEST_USER_ADDRESS         ((PVOID)0x000006FBFFFEFFFFULL)
#define MM_SHARED_USER_DATA_VA          0x7FFE0000ULL

/* Windows Internals, 6th ed., part 2, figure 10-25. */
typedef struct _HARDWARE_PTE
{
    ULONG64 Valid : 1;
    ULONG64 Reserved0 : 1;
    ULONG64 Cache : 3;
    ULONG64 Accessed : 1;
    ULONG64 Dirty : 1;
    ULONG64 Owner : 2;
    ULONG64 Execute : 1;
    ULONG64 Write : 1;
    ULONG64 Reserved1 : 1;
    ULONG64 CopyOnWrite : 1;
    ULONG64 PageFrameNumber : 37;
    ULONG64 Reserved2 : 2;
    ULONG64 Exception : 1;
    ULONG64 SoftwareWsIndex : 11;
} HARDWARE_PTE, *PHARDWARE_PTE;

/* Invalid entries are interpreted by ARM3, never by the TLB. */
typedef struct _MMPTE_SOFTWARE
{
    ULONG64 Valid : 1;
    ULONG64 Protection : 5;
    ULONG64 PageFileLow : 4;
    ULONG64 Prototype : 1;
    ULONG64 Transition : 1;
    ULONG64 UsedPageTableEntries : 11;
    ULONG64 Reserved : 9;
    ULONG64 PageFileHigh : 32;
} MMPTE_SOFTWARE, *PMMPTE_SOFTWARE;

typedef struct _MMPTE_TRANSITION
{
    ULONG64 Valid : 1;
    ULONG64 Protection : 5;
    ULONG64 Reserved : 4;
    ULONG64 Prototype : 1;
    ULONG64 Transition : 1;
    ULONG64 Reserved1 : 1;
    ULONG64 PageFrameNumber : 37;
    ULONG64 Reserved2 : 14;
} MMPTE_TRANSITION;

typedef struct _MMPTE_PROTOTYPE
{
    ULONG64 Valid : 1;
    ULONG64 Protection : 5;
    ULONG64 Reserved : 2;
    ULONG64 ReadOnly : 1;
    ULONG64 Reserved1 : 1;
    ULONG64 Prototype : 1;
    ULONG64 Reserved2 : 3;
    ULONG64 ProtoAddress : 50;
} MMPTE_PROTOTYPE;

typedef struct _MMPTE_SUBSECTION
{
    ULONG64 Valid : 1;
    ULONG64 Protection : 5;
    ULONG64 Reserved : 4;
    ULONG64 Prototype : 1;
    ULONG64 Reserved1 : 3;
    ULONG64 SubsectionAddress : 50;
} MMPTE_SUBSECTION;

typedef struct _MMPTE_LIST
{
    ULONG64 Valid : 1;
    ULONG64 OneEntry : 1;
    ULONG64 Reserved : 8;
    ULONG64 Prototype : 1;
    ULONG64 Transition : 1;
    ULONG64 Reserved1 : 20;
    ULONG64 NextEntry : 32;
} MMPTE_LIST;

typedef struct _MMPTE
{
    union
    {
        ULONG_PTR Long;
        HARDWARE_PTE Hard;
        HARDWARE_PTE Flush;
        MMPTE_SOFTWARE Soft;
        MMPTE_TRANSITION Trans;
        MMPTE_PROTOTYPE Proto;
        MMPTE_SUBSECTION Subsect;
        MMPTE_LIST List;
    } u;
} MMPTE, *PMMPTE, MMPDE, *PMMPDE, MMPPE, *PMMPPE, MMPXE, *PMMPXE;

#endif /* _IA64_MMTYPES_H */
