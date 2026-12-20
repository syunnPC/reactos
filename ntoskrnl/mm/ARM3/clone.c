/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     User address space inheritance
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#define MODULE_INVOLVED_IN_ARM3
#include <mm/ARM3/miarm.h>

static
VOID
MiDiscardCloneVads(
    _In_ PEPROCESS Process,
    _In_opt_ PMMVAD Vad)
{
    PMMVAD Next;
    PLIST_ENTRY Head, Entry;

    for (; Vad; Vad = Next)
    {
        Next = Vad->RightChild;
        if (MI_IS_ROSMM_VAD(Vad))
        {
            Head = &((PMEMORY_AREA)Vad)->SectionData.RegionListHead;
            while (!IsListEmpty(Head))
            {
                Entry = RemoveHeadList(Head);
                ExFreePoolWithTag(CONTAINING_RECORD(Entry, MM_REGION, RegionListEntry), TAG_MM_REGION);
            }
        }
        else
        {
            PsReturnProcessNonPagedPoolQuota(Process, sizeof(MMVAD_LONG));
        }
        ExFreePool(Vad);
    }
}

/* Stage the entire tree before publishing any segments of an image. */
static
NTSTATUS
MiCloneVads(
    _In_ PEPROCESS Process,
    _In_ PEPROCESS Parent)
{
    PMMVAD Source, Vad, First = NULL;
    PMMADDRESS_NODE Node;
    PMEMORY_AREA Area;
    PLIST_ENTRY Head, Entry;
    PMM_REGION Region;
    PMM_SECTION_SEGMENT Segment;
    PMM_IMAGE_SECTION_OBJECT Image;
    NTSTATUS Status;
    KIRQL OldIrql;

    Node = Parent->VadRoot.BalancedRoot.RightChild;
    while (Node && Node->LeftChild)
        Node = Node->LeftChild;
    for (; Node; Node = MiGetNextNode(Node))
    {
        Source = (PMMVAD)Node;
        /* An MDL mapping belongs to the process that locked it. */
        if (Source->u.VadFlags.VadType == VadDevicePhysicalMemory ||
            (!Source->u.VadFlags.PrivateMemory && !Source->u2.VadFlags2.Inherit))
            continue;
#if _MI_PAGING_LEVELS == 4
        if (Source->StartingVpn == (MM_SHARED_USER_DATA_VA >> PAGE_SHIFT))
            continue;
#endif
        if (MI_IS_ROSMM_VAD(Source))
        {
            Area = (PMEMORY_AREA)Source;
            if (Area->DeleteInProgress)
            {
                Status = STATUS_RETRY;
                goto Failure;
            }
            Vad = ExAllocatePoolWithTag(NonPagedPool, sizeof(MEMORY_AREA), TAG_MAREA);
            if (!Vad)
                goto NoMemory;
            RtlCopyMemory(Vad, Source, sizeof(MEMORY_AREA));
            Vad->RightChild = First;
            First = Vad;

            Head = &Area->SectionData.RegionListHead;
            Area = (PMEMORY_AREA)Vad;
            InitializeListHead(&Area->SectionData.RegionListHead);
            for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
            {
                Region = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Region), TAG_MM_REGION);
                if (!Region)
                    goto NoMemory;
                *Region = *CONTAINING_RECORD(Entry, MM_REGION, RegionListEntry);
                InsertTailList(&Area->SectionData.RegionListHead, &Region->RegionListEntry);
            }
        }
        else
        {
            Status = PsChargeProcessNonPagedPoolQuota(Process, sizeof(MMVAD_LONG));
            if (!NT_SUCCESS(Status))
                goto Failure;

            Vad = ExAllocatePoolWithTag(NonPagedPool, sizeof(MMVAD_LONG), 'ldaV');
            if (!Vad)
            {
                PsReturnProcessNonPagedPoolQuota(Process, sizeof(MMVAD_LONG));
                goto NoMemory;
            }
            RtlCopyMemory(Vad, Source, sizeof(MMVAD_LONG));
            Vad->RightChild = First;
            First = Vad;
            if (Vad->u.VadFlags.PrivateMemory)
            {
                /* Only the calling thread can resume on its inherited TEB. */
                Vad->u2.VadFlags2.Inherit =
                    Vad->u2.VadFlags2.OneSecured && Parent == PsGetCurrentThread()->ThreadsProcess &&
                    Vad->StartingVpn == ((ULONG_PTR)PsGetCurrentThread()->Tcb.Teb >> PAGE_SHIFT);
            }
        }
    }

    MiLockProcessWorkingSetUnsafe(Process, PsGetCurrentThread());
    while (First)
    {
        Vad = First;
        First = Vad->RightChild;
        if (MI_IS_ROSMM_VAD(Vad))
        {
            Segment = ((PMEMORY_AREA)Vad)->SectionData.Segment;
            InterlockedIncrement64(Segment->ReferenceCount);
            if (Vad->u.VadFlags.VadType == VadImageMap)
            {
                Image = ImageSectionObjectFromSegment(Segment);
                if (Segment == Image->Segments)
                    InterlockedIncrement(&Image->MapCount);
            }
        }
        else
        {
            if (!Vad->u.VadFlags.PrivateMemory)
            {
                OldIrql = MiAcquirePfnLock();
                Vad->ControlArea->NumberOfMappedViews++;
                Vad->ControlArea->NumberOfUserReferences++;
                MiReleasePfnLock(OldIrql);
            }
            Process->VirtualSize += (Vad->EndingVpn - Vad->StartingVpn + 1) << PAGE_SHIFT;
        }
        MiInsertVad(Vad, &Process->VadRoot);
    }
    Process->PeakVirtualSize = Process->VirtualSize;
    Process->CommitChargePeak = Process->CommitCharge = Parent->CommitCharge;
    MiUnlockProcessWorkingSetUnsafe(Process, PsGetCurrentThread());
    return STATUS_SUCCESS;

NoMemory:
    Status = STATUS_INSUFFICIENT_RESOURCES;
Failure:
    MiDiscardCloneVads(Process, First);
    return Status;
}

static
NTSTATUS
MiClonePrivatePte(
    _In_ PEPROCESS Process,
    _In_ PMMPTE PointerPte,
    _In_ MMPTE Pte)
{
    PFN_NUMBER Page, Copy;
    PMMPFN Pfn;
    KIRQL OldIrql;

    if (Pte.u.Hard.Valid || Pte.u.Soft.Transition)
    {
        OldIrql = MiAcquirePfnLock();
        Page = PFN_FROM_PTE(&Pte);
        Pfn = MiGetPfnEntry(Page);
        /* Transition pages have a single backing PTE. Locked pages can
         * be modified through a system mapping without a write fault. */
        if (!Pte.u.Hard.Valid || Pfn->u3.e2.ReferenceCount > 1 || MI_IS_PAGE_WRITEABLE(&Pte))
        {
            MI_SET_USAGE(MI_USAGE_COW);
            MI_SET_PROCESS(Process);
            Copy = MiRemoveAnyPage(MI_GET_NEXT_PROCESS_COLOR(Process));
            if (!Copy)
            {
                MiReleasePfnLock(OldIrql);
                return STATUS_NO_MEMORY;
            }
            if (!MiCopyPfn(Copy, Page))
            {
                MiInsertPageInFreeList(Copy);
                MiReleasePfnLock(OldIrql);
                return STATUS_NO_MEMORY;
            }
            MiInitializePfn(Copy, PointerPte, TRUE);
            /* The copy has no claim on the original paging file slot. */
            MI_MAKE_SOFTWARE_PTE(&MiGetPfnEntry(Copy)->OriginalPte, Pfn->OriginalPte.u.Soft.Protection);
            Pte.u.Hard.PageFrameNumber = Copy;
            if (!Pte.u.Hard.Valid)
                MiDecrementShareCount(MiGetPfnEntry(Copy), Copy);
        }
        else
        {
            Pfn->u2.ShareCount++;
            MiGetPfnEntry(PFN_FROM_PTE(MiAddressToPte(PointerPte)))->u2.ShareCount++;
        }
        MiReleasePfnLock(OldIrql);
    }
    else if (Pte.u.Soft.PageFileHigh)
    {
        /* A paging file slot cannot be owned by two private PTEs. */
        NTSTATUS Status;
        ULONG Protection = Pte.u.Soft.Protection;

        OldIrql = MiAcquirePfnLock();
        MI_SET_USAGE(MI_USAGE_PAGE_FILE);
        MI_SET_PROCESS(Process);
        Page = MiRemoveAnyPage(MI_GET_NEXT_PROCESS_COLOR(Process));
        MiReleasePfnLock(OldIrql);
        if (!Page)
            return STATUS_NO_MEMORY;

        Status = MiReadPageFile(Page, Pte.u.Soft.PageFileLow, Pte.u.Soft.PageFileHigh);
        OldIrql = MiAcquirePfnLock();
        if (!NT_SUCCESS(Status))
        {
            MiInsertPageInFreeList(Page);
            MiReleasePfnLock(OldIrql);
            return Status;
        }
        MiInitializePfn(Page, PointerPte, TRUE);
        MI_MAKE_SOFTWARE_PTE(&MiGetPfnEntry(Page)->OriginalPte, Protection);
        MI_MAKE_TRANSITION_PTE(&Pte, Page, Protection);
        MiDecrementShareCount(MiGetPfnEntry(Page), Page);
        MiReleasePfnLock(OldIrql);
    }

    if (Pte.u.Hard.Valid)
        MI_WRITE_VALID_PTE(PointerPte, Pte);
    else
        MI_WRITE_INVALID_PTE(PointerPte, Pte);
    return STATUS_SUCCESS;
}

static
NTSTATUS
MiCloneSectionPte(
    _In_ PEPROCESS Process,
    _In_ PMEMORY_AREA Area,
    _In_ PVOID Address,
    _In_ MMPTE Pte)
{
    PFN_NUMBER Page;
    PMMPFN Pfn;
    KIRQL OldIrql;
    NTSTATUS Status;
    BOOLEAN Shared = FALSE;

    if (!Pte.u.Hard.Valid && Pte.u.Soft.Transition)
    {
        SWAPENTRY SwapEntry = Pte.u.Long >> 1;
        PMM_REGION Region;
        ULONG Protection;

        if (SwapEntry == MM_WAIT_ENTRY)
            return STATUS_RETRY;
        Status = MmRequestPageMemoryConsumer(MC_USER, TRUE, &Page);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = MmReadFromSwapPage(SwapEntry, Page);
        if (!NT_SUCCESS(Status))
            goto Failure;

        Region = MmFindRegion((PVOID)MA_GetStartingAddress(Area), &Area->SectionData.RegionListHead, Address, NULL);
        Protection = MiMakeProtectionMask(Region->Protect);
        Pte.u.Long = MmProtectToPteMask[Protection];
        Pte.u.Hard.Valid = (Protection != MM_NOACCESS && !(Protection & MM_GUARDPAGE));
        MI_MAKE_OWNER_PAGE(&Pte);
        MI_MAKE_DIRTY_PAGE(&Pte);
        Pte.u.Hard.PageFrameNumber = Page;
    }
    else
    {
        Page = PFN_FROM_PTE(&Pte);
        OldIrql = MiAcquirePfnLock();
        Pfn = MiGetPfnEntry(Page);
        if (Pfn->u3.e2.ReferenceCount == Pfn->u2.ShareCount && Pfn->u3.e2.ReferenceCount != MAXUSHORT)
        {
            MmReferencePage(Page);
            Shared = TRUE;
        }
        MiReleasePfnLock(OldIrql);
        if (!Shared)
        {
            /* An MDL may still write directly to the old frame. */
            Status = MmRequestPageMemoryConsumer(MC_USER, TRUE, &Page);
            if (!NT_SUCCESS(Status))
                return Status;
            if (!MiCopyPfn(Page, PFN_FROM_PTE(&Pte)))
            {
                Status = STATUS_NO_MEMORY;
                goto Failure;
            }
            Pte.u.Hard.PageFrameNumber = Page;
            MI_MAKE_DIRTY_PAGE(&Pte);
        }
    }

    Status = MmCreateVirtualMapping(Process, Address, PAGE_READONLY, Page);
    if (!NT_SUCCESS(Status))
        goto Failure;
    if (!MiTryInsertRmap(Page, Process, Address))
    {
        MmDeleteVirtualMapping(Process, Address, NULL, NULL);
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Failure;
    }

    MiLockProcessWorkingSetUnsafe(Process, PsGetCurrentThread());
    MiStorePte(MiAddressToPte(Address), Pte);
    MiUnlockProcessWorkingSetUnsafe(Process, PsGetCurrentThread());
    return STATUS_SUCCESS;

Failure:
    if (Shared)
    {
        OldIrql = MiAcquirePfnLock();
        MmDereferencePage(Page);
        MiReleasePfnLock(OldIrql);
    }
    else
    {
        MmReleasePageMemoryConsumer(MC_USER, Page);
    }
    return Status;
}

static
NTSTATUS
MiInstallClonePtes(
    _In_ PEPROCESS Process,
    _In_opt_ PMEMORY_AREA Area,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ PMMPTE Buffer)
{
    PVOID Address = (PVOID)(Start << PAGE_SHIFT);
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG_PTR Vpn;
    MMPTE Pte;

    if (!Area)
    {
        MiLockProcessWorkingSetUnsafe(Process, PsGetCurrentThread());
        MiMakePdeExistAndMakeValid(MiAddressToPde(Address), Process, MM_NOIRQL);
    }

    for (Vpn = Start; Vpn < End; ++Vpn)
    {
        Pte = Buffer[Vpn - Start];
        if (!Pte.u.Long)
            continue;

        Address = (PVOID)(Vpn << PAGE_SHIFT);
        if (Area)
        {
            Status = MiCloneSectionPte(Process, Area, Address, Pte);
            if (!NT_SUCCESS(Status))
                break;
            continue;
        }

        MiIncrementPageTableReferences(Address);
        Status = MiClonePrivatePte(Process, MiAddressToPte(Address), Pte);
        if (!NT_SUCCESS(Status))
        {
            /* VAD deletion only visits populated PTEs. */
            KIRQL OldIrql = MiAcquirePfnLock();
            if (!MiDecrementPageTableReferences(Address))
                MiDeletePde(MiAddressToPde(Address), Process);
            MiReleasePfnLock(OldIrql);
            break;
        }
    }

    if (!Area)
        MiUnlockProcessWorkingSetUnsafe(Process, PsGetCurrentThread());
    return Status;
}

static
NTSTATUS
MiCloneVadPages(
    _In_ PEPROCESS Process,
    _In_ PEPROCESS Parent,
    _In_ PMMVAD Vad,
    _Out_ PMMPTE Buffer)
{
    KAPC_STATE ApcState;
    PMEMORY_AREA Area = MI_IS_ROSMM_VAD(Vad) ? (PMEMORY_AREA)Vad : NULL;
    PMM_SECTION_SEGMENT Segment = Area ? Area->SectionData.Segment : NULL;
    ULONG_PTR Start = Vad->StartingVpn, End, Vpn, Entry;
    PMMPTE PointerPte;
    MMPTE Pte;
    PVOID Address;
    LARGE_INTEGER Offset;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN HavePages;
    BOOLEAN CopyOnWrite = TRUE;

#ifdef _M_IA64
    /* Trap entry must spill registers before handling a write fault. Keep
     * every thread's backing store writable, including the caller's current
     * register stack if it has switched to a different allocation. */
    PKTHREAD Thread = KeGetCurrentThread();
    if (!Area && Vad->u.VadFlags.BackingStore)
        CopyOnWrite = FALSE;
    else if (!Area && Parent == PsGetCurrentThread()->ThreadsProcess && Thread->TrapFrame)
    {
        ULONG_PTR BspVpn = Thread->TrapFrame->RsBSP >> PAGE_SHIFT;
        if (BspVpn >= Start && BspVpn <= Vad->EndingVpn)
            CopyOnWrite = FALSE;
    }
#endif

    if (Segment && (*Segment->Flags & MM_PHYSICALMEMORY_SEGMENT))
        return STATUS_SUCCESS;

    while (Start <= Vad->EndingVpn)
    {
        Address = (PVOID)(Start << PAGE_SHIFT);
        End = min(Vad->EndingVpn + 1, (Start | (PTE_PER_PAGE - 1)) + 1);
        HavePages = FALSE;

        KeStackAttachProcess(&Parent->Pcb, &ApcState);
        if (Segment)
            MmLockSectionSegment(Segment);
        MiLockProcessWorkingSetUnsafe(Parent, PsGetCurrentThread());
#if _MI_PAGING_LEVELS >= 4
        if (!MiAddressToPxe(Address)->u.Hard.Valid)
            End = (ULONG_PTR)MiPxeToAddress(MiAddressToPxe(Address) + 1) >> PAGE_SHIFT;
        else
#endif
#if _MI_PAGING_LEVELS >= 3
            if (!MiAddressToPpe(Address)->u.Hard.Valid)
            End = (ULONG_PTR)MiPpeToAddress(MiAddressToPpe(Address) + 1) >> PAGE_SHIFT;
        else
#endif
            if (MiAddressToPde(Address)->u.Hard.Valid)
        {
            PointerPte = MiAddressToPte(Address);
            for (Vpn = Start; Vpn < End; ++Vpn, ++PointerPte)
            {
                Pte = *PointerPte;
                Buffer[Vpn - Start].u.Long = 0;
                if (!Pte.u.Long)
                    continue;
                if (Segment)
                {
                    if (Pte.u.Hard.Valid || !Pte.u.Soft.Transition)
                    {
                        Offset.QuadPart = Area->SectionData.ViewOffset + ((Vpn - Vad->StartingVpn) << PAGE_SHIFT);
                        Entry = MmGetPageEntrySectionSegment(Segment, &Offset);
                        if (!IS_SWAP_FROM_SSE(Entry) && PFN_FROM_SSE(Entry) == PFN_FROM_PTE(&Pte))
                            continue;
                    }
                }
                else if (
                    Pte.u.Hard.Valid ? MiGetPfnEntry(PFN_FROM_PTE(&Pte))->u3.e1.PrototypePte : Pte.u.Soft.Prototype)
                {
                    /* Shared pages will fault in from the inherited section. */
                    continue;
                }
                if (CopyOnWrite && Pte.u.Hard.Valid && MI_IS_PAGE_WRITEABLE(&Pte))
                {
#ifdef MI_MAKE_READ_ONLY_PAGE
                    MI_MAKE_READ_ONLY_PAGE(&Pte);
#else
                    Pte.u.Hard.Write = 0;
#ifdef CONFIG_SMP
                    Pte.u.Hard.Writable = 0;
#endif
#endif
                    Pte.u.Hard.CopyOnWrite = 1;
                    MI_UPDATE_VALID_PTE(PointerPte, Pte);
                }
                Buffer[Vpn - Start] = Pte;
                HavePages = TRUE;
            }
        }
        MiUnlockProcessWorkingSetUnsafe(Parent, PsGetCurrentThread());
        KeUnstackDetachProcess(&ApcState);

        if (HavePages)
            Status = MiInstallClonePtes(Process, Area, Start, End, Buffer);
        if (Segment)
            MmUnlockSectionSegment(Segment);
        if (!NT_SUCCESS(Status))
            break;
        Start = End;
    }
    return Status;
}

NTSTATUS
NTAPI
MiCloneProcessAddressSpace(
    _In_ PEPROCESS Process,
    _In_ PEPROCESS Parent)
{
    NTSTATUS Status;
    PMMADDRESS_NODE Node;
    PMMPTE Buffer;
    PETHREAD Thread = PsGetCurrentThread();
    KAPC_STATE ApcState;

    Buffer = ExAllocatePoolWithTag(NonPagedPool, PAGE_SIZE, 'nlCM');
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!ExAcquireRundownProtection(&Parent->RundownProtect))
    {
        ExFreePoolWithTag(Buffer, 'nlCM');
        return STATUS_PROCESS_IS_TERMINATING;
    }

    MmLockAddressSpace(&Parent->Vm);
    MmLockAddressSpace(&Process->Vm);
    if (Parent->VmDeleted || !Parent->Peb)
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
        goto Exit;
    }

    Status = MiCloneVads(Process, Parent);
    if (!NT_SUCCESS(Status))
        goto Exit;

    /* Serialize parent faults while switching between the two page tables. */
    KeStackAttachProcess(&Parent->Pcb, &ApcState);
    MiLockProcessWorkingSetUnsafe(Parent, Thread);
    Parent->ForkInProgress = Thread;
    MiUnlockProcessWorkingSetUnsafe(Parent, Thread);
    KeUnstackDetachProcess(&ApcState);

    Node = Process->VadRoot.BalancedRoot.RightChild;
    while (Node && Node->LeftChild)
        Node = Node->LeftChild;
    for (; Node; Node = MiGetNextNode(Node))
    {
#if _MI_PAGING_LEVELS == 4
        if (Node->StartingVpn == (MM_SHARED_USER_DATA_VA >> PAGE_SHIFT))
            continue;
#endif
        Status = MiCloneVadPages(Process, Parent, (PMMVAD)Node, Buffer);
        if (!NT_SUCCESS(Status))
            break;
    }

    KeStackAttachProcess(&Parent->Pcb, &ApcState);
    KeFlushEntireTb(TRUE, TRUE);
    MiLockProcessWorkingSetUnsafe(Parent, Thread);
    Parent->ForkInProgress = NULL;
    MiUnlockProcessWorkingSetUnsafe(Parent, Thread);
    KeUnstackDetachProcess(&ApcState);
    if (NT_SUCCESS(Status))
    {
        Process->Pcb.ExecuteOptions = Parent->Pcb.ExecuteOptions;
        Process->Peb = Parent->Peb;
        Process->SectionBaseAddress = Parent->SectionBaseAddress;
    }
Exit:
    MmUnlockAddressSpace(&Process->Vm);
    MmUnlockAddressSpace(&Parent->Vm);
    ExReleaseRundownProtection(&Parent->RundownProtect);
    ExFreePoolWithTag(Buffer, 'nlCM');

    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            Process->Peb->InheritedAddressSpace = TRUE;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }
    return Status;
}
