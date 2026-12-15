/*
 * PROJECT:     ReactOS HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Bus-master DMA adapters and software map registers
 */

#define TAG_DMA 'amDH'

typedef struct _HALP_DMA_RANGE
{
    struct _HALP_DMA_RANGE *Next;
    INTERFACE_TYPE Type;
    ULONG FirstBus;
    ULONG LastBus;
    ULONG64 SystemBase;
    ULONG64 DeviceBase;
    ULONG64 Size;
} HALP_DMA_RANGE, *PHALP_DMA_RANGE;

typedef struct _HALP_DMA_RUN
{
    PMDL Mdl;
    ULONG Offset;
    ULONG Length;
    PUCHAR SystemVa;
    PUCHAR Bounce;
} HALP_DMA_RUN, *PHALP_DMA_RUN;

typedef struct _HALP_DMA_MAP
{
    LIST_ENTRY Link;
    PADAPTER_OBJECT Adapter;
    PDRIVER_CONTROL Routine;
    PDEVICE_OBJECT Device;
    PIRP Irp;
    PVOID Context;
    ULONG Count;
    ULONG Used;
    ULONG RunCount;
    ULONG BouncePages;
    ULONG BounceUsed;
    ULONG ReserveIndex;
    PUCHAR Buffer;
    BOOLEAN WriteToDevice;
    BOOLEAN AllocatedList;
    PMDL Target;
    HALP_DMA_RUN Runs[];
} HALP_DMA_MAP, *PHALP_DMA_MAP;

struct _ADAPTER_OBJECT
{
    DMA_ADAPTER Header;
    INTERFACE_TYPE Type;
    ULONG Bus;
    ULONG64 Mask;
    ULONG MaximumLength;
    ULONG Registers;
    ULONG Alignment;
    BOOLEAN ScatterGather;
    PHALP_DMA_RANGE Range;
    KSPIN_LOCK Lock;
    LIST_ENTRY Queue;
    PHALP_DMA_MAP Active;
    PUCHAR Reserve;
    RTL_BITMAP Bitmap;
};

static PHALP_DMA_RANGE HalpDmaRanges;
static DMA_OPERATIONS HalpDmaOperations;
static DMA_OPERATIONS HalpDmaOperationsV1;

/* Firmware bus windows are registered before device enumeration. */
BOOLEAN
HalpRegisterDmaRange(
    INTERFACE_TYPE Type,
    ULONG FirstBus,
    ULONG LastBus,
    ULONG64 SystemBase,
    ULONG64 DeviceBase,
    ULONG64 Size)
{
    PHALP_DMA_RANGE Range;

    if (!Size || FirstBus > LastBus || SystemBase > MAXLONGLONG || Size - 1 > MAXLONGLONG - SystemBase ||
        Size - 1 > ~0ULL - DeviceBase)
        return FALSE;

    Range = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Range), TAG_DMA);
    if (!Range)
        return FALSE;

    Range->Type = Type;
    Range->FirstBus = FirstBus;
    Range->LastBus = LastBus;
    Range->SystemBase = SystemBase;
    Range->DeviceBase = DeviceBase;
    Range->Size = Size;
    Range->Next = HalpDmaRanges;
    HalpDmaRanges = Range;
    return TRUE;
}

static PHALP_DMA_RANGE
HalpDmaFindRange(PADAPTER_OBJECT Adapter, PHALP_DMA_RANGE Range)
{
    while (Range && (Range->Type != Adapter->Type || Adapter->Bus < Range->FirstBus || Adapter->Bus > Range->LastBus))
        Range = Range->Next;
    return Range;
}

static BOOLEAN
HalpDmaTranslate(PADAPTER_OBJECT Adapter, ULONG64 Physical, SIZE_T Length, PULONG64 Logical)
{
    PHALP_DMA_RANGE Range;
    ULONG64 Offset;

    if (Adapter && Adapter->Range)
    {
        for (Range = Adapter->Range; Range; Range = HalpDmaFindRange(Adapter, Range->Next))
        {
            Offset = Physical - Range->SystemBase;
            if (Offset < Range->Size && Length <= Range->Size - Offset && Range->DeviceBase + Offset <= Adapter->Mask &&
                Length - 1 <= Adapter->Mask - (Range->DeviceBase + Offset))
            {
                *Logical = Range->DeviceBase + Offset;
                return TRUE;
            }
        }
        return FALSE;
    }

    if (Adapter && (Physical > Adapter->Mask || Length - 1 > Adapter->Mask - Physical))
        return FALSE;

    *Logical = Physical;
    return TRUE;
}

static PVOID
HalpDmaAllocateMemory(PADAPTER_OBJECT Adapter, SIZE_T Size, MEMORY_CACHING_TYPE Cache, PPHYSICAL_ADDRESS Logical)
{
    PHALP_DMA_RANGE Range = Adapter->Range;
    PHYSICAL_ADDRESS Low, High, Boundary = {0};
    ULONG64 Limit;
    PVOID Buffer;

    do
    {
        Low.QuadPart = 0;
        High.QuadPart = min(Adapter->Mask, MAXLONGLONG);
        if (Range)
        {
            if (Range->DeviceBase > Adapter->Mask)
                goto Next;
            Limit = min(Range->Size - 1, Adapter->Mask - Range->DeviceBase);
            Low.QuadPart = Range->SystemBase;
            High.QuadPart = Range->SystemBase + Limit;
        }

        /* The MM accepts inclusive PFN limits, even for a partial last page. */
        High.QuadPart -= BYTE_OFFSET((ULONG64)High.QuadPart + 1);
        if (High.QuadPart - Low.QuadPart >= (LONGLONG)Size - 1)
        {
            Buffer = MmAllocateContiguousMemorySpecifyCache(Size, Low, High, Boundary, Cache);
            if (Buffer)
            {
                if (HalpDmaTranslate(
                        Adapter, MmGetPhysicalAddress(Buffer).QuadPart, Size, (PULONG64)&Logical->QuadPart))
                    return Buffer;
                MmFreeContiguousMemorySpecifyCache(Buffer, Size, Cache);
            }
        }
Next:
        if (!Range)
            break;
        Range = HalpDmaFindRange(Adapter, Range->Next);
    } while (Range);

    return NULL;
}

PVOID
NTAPI
HalAllocateCommonBuffer(PADAPTER_OBJECT Adapter, ULONG Length, PPHYSICAL_ADDRESS Logical, BOOLEAN CacheEnabled)
{
    PVOID Buffer;

    /* Shared rings must remain visible without explicit ownership changes. */
    if (!Length)
        return NULL;
    Buffer = HalpDmaAllocateMemory(Adapter, ROUND_TO_PAGES((SIZE_T)Length), MmNonCached, Logical);
    if (Buffer)
    {
        RtlZeroMemory(Buffer, Length);
        KeFlushWriteBuffer();
    }
    return Buffer;
}

VOID
NTAPI
HalFreeCommonBuffer(
    PADAPTER_OBJECT Adapter,
    ULONG Length,
    PHYSICAL_ADDRESS Logical,
    PVOID VirtualAddress,
    BOOLEAN CacheEnabled)
{
    KeFlushWriteBuffer();
    MmFreeContiguousMemorySpecifyCache(VirtualAddress, ROUND_TO_PAGES((SIZE_T)Length), MmNonCached);
}

BOOLEAN
NTAPI
HalFlushCommonBuffer(PADAPTER_OBJECT Adapter, ULONG Length, PHYSICAL_ADDRESS Logical, PVOID VirtualAddress)
{
    ULONG64 Address;

    KeFlushWriteBuffer();
    return Length && HalpDmaTranslate(Adapter, MmGetPhysicalAddress(VirtualAddress).QuadPart, Length, &Address) &&
           Address == (ULONG64)Logical.QuadPart;
}

/* Only the pool fast path of the contiguous allocator is available at DISPATCH_LEVEL.
 * Reserve reachable pages at PASSIVE_LEVEL when DMA cannot reach all of RAM. */
static BOOLEAN
HalpDmaNeedsReserve(PADAPTER_OBJECT Adapter)
{
    PPHYSICAL_MEMORY_RANGE Memory, Entry;
    ULONG64 Address;
    BOOLEAN Needed = FALSE;

    if (!Adapter->ScatterGather)
        return TRUE;
    if (!Adapter->Range && Adapter->Mask == ~0ULL)
        return FALSE;

    Memory = MmGetPhysicalMemoryRanges();
    if (!Memory)
        return TRUE;

    for (Entry = Memory; Entry->NumberOfBytes.QuadPart; Entry++)
    {
        if (!HalpDmaTranslate(Adapter, Entry->BaseAddress.QuadPart, Entry->NumberOfBytes.QuadPart, &Address))
        {
            Needed = TRUE;
            break;
        }
    }
    ExFreePool(Memory);
    return Needed;
}

static BOOLEAN
HalpDmaReserve(PADAPTER_OBJECT Adapter)
{
    ULONG Count = Adapter->Registers;
    PULONG Bits;
    PHYSICAL_ADDRESS Logical;

    /* A single MDL has a 16-bit size including its PFN array. */
    Count = min(Count, (MAXUSHORT - sizeof(MDL)) / sizeof(PFN_NUMBER));
    while (Count)
    {
        Adapter->Reserve = HalpDmaAllocateMemory(Adapter, (SIZE_T)Count << PAGE_SHIFT, MmCached, &Logical);
        if (Adapter->Reserve)
            break;
        Count /= 2;
    }
    if (!Count)
        return FALSE;

    Bits = ExAllocatePoolWithTag(NonPagedPool, ((Count + 31) / 32) * sizeof(ULONG), TAG_DMA);
    if (!Bits)
    {
        MmFreeContiguousMemory(Adapter->Reserve);
        return FALSE;
    }
    RtlInitializeBitMap(&Adapter->Bitmap, Bits, Count);
    RtlClearAllBits(&Adapter->Bitmap);
    Adapter->Registers = Count;
    return TRUE;
}

PADAPTER_OBJECT
NTAPI
HalGetAdapter(PDEVICE_DESCRIPTION Description, PULONG NumberOfMapRegisters)
{
    PADAPTER_OBJECT Adapter;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Handle;
    NTSTATUS Status;

    if (!Description->Master || Description->Version > DEVICE_DESCRIPTION_VERSION2)
        return NULL;

    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ObCreateObject(
        KernelMode, IoAdapterObjectType, &Attributes, KernelMode, NULL, sizeof(*Adapter), 0, 0, (PVOID *)&Adapter);
    if (!NT_SUCCESS(Status))
        return NULL;
    Status = ObInsertObject(Adapter, NULL, FILE_READ_DATA | FILE_WRITE_DATA, 1, (PVOID *)&Adapter, &Handle);
    if (!NT_SUCCESS(Status))
        return NULL;
    ZwClose(Handle);

    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->Header.Size = sizeof(DMA_ADAPTER);
    /* The first two interfaces share a version 1 header. Only the table size changes. */
    Adapter->Header.Version = 1;
    Adapter->Header.DmaOperations =
        Description->Version == DEVICE_DESCRIPTION_VERSION2 ? &HalpDmaOperations : &HalpDmaOperationsV1;
    Adapter->ScatterGather = Description->ScatterGather;
    Adapter->Type = Description->InterfaceType;
    Adapter->Bus = Description->BusNumber;
    Adapter->Range = HalpDmaFindRange(Adapter, HalpDmaRanges);
    if (Description->Dma64BitAddresses)
        Adapter->Mask = ~0ULL;
    else if (Description->Dma32BitAddresses || (Adapter->Type == PCIBus && Adapter->ScatterGather))
        Adapter->Mask = MAXULONG;
    else
        Adapter->Mask = 0xFFFFFF;

    Adapter->Alignment = HalpDmaCacheAlignment();
    Adapter->MaximumLength = Description->MaximumLength;
    Adapter->Registers = ADDRESS_AND_SIZE_TO_SPAN_PAGES(PAGE_SIZE - 1, Adapter->MaximumLength);
    InitializeListHead(&Adapter->Queue);
    KeInitializeSpinLock(&Adapter->Lock);
    if (HalpDmaNeedsReserve(Adapter) && !HalpDmaReserve(Adapter))
    {
        ObDereferenceObject(Adapter);
        return NULL;
    }
    *NumberOfMapRegisters = Adapter->Registers;
    return Adapter;
}

static PDMA_ADAPTER
NTAPI
HalpGetDmaAdapter(PVOID Context, PDEVICE_DESCRIPTION Description, PULONG NumberOfMapRegisters)
{
    return (PDMA_ADAPTER)HalGetAdapter(Description, NumberOfMapRegisters);
}

VOID
NTAPI
HalPutDmaAdapter(PADAPTER_OBJECT Adapter)
{
    if (Adapter->Reserve)
    {
        MmFreeContiguousMemory(Adapter->Reserve);
        ExFreePoolWithTag(Adapter->Bitmap.Buffer, TAG_DMA);
    }
    ObDereferenceObject(Adapter);
}

static ULONG
NTAPI
HalpDmaAlignment(PDMA_ADAPTER Adapter)
{
    return ((PADAPTER_OBJECT)Adapter)->Alignment;
}

static BOOLEAN
HalpDmaAllocatePages(PHALP_DMA_MAP Map, ULONG Pages)
{
    PADAPTER_OBJECT Adapter = Map->Adapter;
    SIZE_T Size = (SIZE_T)Pages << PAGE_SHIFT;
    PHYSICAL_ADDRESS Logical;
    KIRQL Irql;

    Map->BouncePages = Pages;
    Map->ReserveIndex = MAXULONG;
    if (!Pages)
        return TRUE;

    if (Adapter->Reserve)
    {
        KeAcquireSpinLock(&Adapter->Lock, &Irql);
        Map->ReserveIndex = RtlFindClearBitsAndSet(&Adapter->Bitmap, Pages, 0);
        KeReleaseSpinLock(&Adapter->Lock, Irql);
        if (Map->ReserveIndex != MAXULONG)
            Map->Buffer = Adapter->Reserve + ((SIZE_T)Map->ReserveIndex << PAGE_SHIFT);
        else
            Map->Buffer = HalpDmaAllocateMemory(Adapter, Size, MmCached, &Logical);
    }
    else
    {
        Map->Buffer = ExAllocatePoolWithTag(NonPagedPool, Size, TAG_DMA);
    }
    return Map->Buffer != NULL;
}

static VOID
HalpDmaFreePages(PHALP_DMA_MAP Map)
{
    PADAPTER_OBJECT Adapter = Map->Adapter;
    KIRQL Irql;

    if (!Map->Buffer)
        return;
    if (Map->ReserveIndex != MAXULONG)
    {
        KeAcquireSpinLock(&Adapter->Lock, &Irql);
        RtlClearBits(&Adapter->Bitmap, Map->ReserveIndex, Map->BouncePages);
        KeReleaseSpinLock(&Adapter->Lock, Irql);
    }
    else if (Adapter->Reserve)
        MmFreeContiguousMemory(Map->Buffer);
    else
        ExFreePoolWithTag(Map->Buffer, TAG_DMA);
}

VOID
NTAPI
IoFreeMapRegisters(PADAPTER_OBJECT Adapter, PVOID MapRegisterBase, ULONG Count)
{
    PHALP_DMA_MAP Map = MapRegisterBase;

    if (Map)
    {
        HalpDmaFreePages(Map);
        ExFreePoolWithTag(Map, TAG_DMA);
    }
}

/* Advance the queue iteratively. Driver callbacks can enqueue other transfers. */
static VOID
HalpDmaDispatch(PADAPTER_OBJECT Adapter, PHALP_DMA_MAP Map)
{
    IO_ALLOCATION_ACTION Action;
    ULONG Count;
    KIRQL Irql;

    for (;;)
    {
        if (Map)
        {
            Count = Map->Count;
            Action = Map->Routine(Map->Device, Map->Irp, Count ? Map : NULL, Map->Context);
            if (Action == KeepObject)
                return;
            if (Action != DeallocateObjectKeepRegisters || !Count)
                IoFreeMapRegisters(Adapter, Map, Count);
        }

        KeAcquireSpinLock(&Adapter->Lock, &Irql);
        if (IsListEmpty(&Adapter->Queue))
            Map = NULL;
        else
            Map = CONTAINING_RECORD(RemoveHeadList(&Adapter->Queue), HALP_DMA_MAP, Link);
        Adapter->Active = Map;
        KeReleaseSpinLock(&Adapter->Lock, Irql);
        if (!Map)
            return;
    }
}

NTSTATUS
NTAPI
HalAllocateAdapterChannel(PADAPTER_OBJECT Adapter, PWAIT_CONTEXT_BLOCK Wcb, ULONG Count, PDRIVER_CONTROL Routine)
{
    PHALP_DMA_MAP Map;
    KIRQL Irql;

    if (Count > Adapter->Registers)
        return STATUS_INSUFFICIENT_RESOURCES;

    Map = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Map) + Count * sizeof(HALP_DMA_RUN), TAG_DMA);
    if (!Map)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Map, sizeof(*Map));
    Map->Adapter = Adapter;
    Map->Count = Count;
    if (!HalpDmaAllocatePages(Map, Count))
    {
        ExFreePoolWithTag(Map, TAG_DMA);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Wcb->DeviceRoutine = Routine;
    Wcb->NumberOfMapRegisters = Count;
    Map->Routine = Routine;
    Map->Device = Wcb->DeviceObject;
    Map->Irp = Wcb->CurrentIrp;
    Map->Context = Wcb->DeviceContext;

    KeAcquireSpinLock(&Adapter->Lock, &Irql);
    if (Adapter->Active)
    {
        InsertTailList(&Adapter->Queue, &Map->Link);
        KeReleaseSpinLock(&Adapter->Lock, Irql);
        return STATUS_SUCCESS;
    }
    Adapter->Active = Map;
    KeReleaseSpinLock(&Adapter->Lock, Irql);
    HalpDmaDispatch(Adapter, Map);
    return STATUS_SUCCESS;
}

static NTSTATUS
NTAPI
HalpAllocateAdapterChannel(
    PDMA_ADAPTER Adapter,
    PDEVICE_OBJECT Device,
    ULONG Count,
    PDRIVER_CONTROL Routine,
    PVOID Context)
{
    WAIT_CONTEXT_BLOCK Wcb;

    Wcb.DeviceObject = Device;
    Wcb.CurrentIrp = Device->CurrentIrp;
    Wcb.DeviceContext = Context;
    return HalAllocateAdapterChannel((PADAPTER_OBJECT)Adapter, &Wcb, Count, Routine);
}

VOID
NTAPI
IoFreeAdapterChannel(PADAPTER_OBJECT Adapter)
{
    PHALP_DMA_MAP Map = Adapter->Active;

    IoFreeMapRegisters(Adapter, Map, Map->Count);
    HalpDmaDispatch(Adapter, NULL);
}

static BOOLEAN
HalpDmaOffset(PMDL Mdl, PVOID CurrentVa, PULONG Offset)
{
    ULONG_PTR Delta = (ULONG_PTR)CurrentVa - (ULONG_PTR)MmGetMdlVirtualAddress(Mdl);

    if (Delta >= Mdl->ByteCount && (Mdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)))
        Delta = (ULONG_PTR)CurrentVa - (ULONG_PTR)Mdl->MappedSystemVa;
    if (Delta >= Mdl->ByteCount)
        return FALSE;
    *Offset = (ULONG)Delta;
    return TRUE;
}

/* A receive must never invalidate a dirty cache line shared with unrelated data. */
static ULONG
HalpDmaDirectRun(PADAPTER_OBJECT Adapter, PMDL Mdl, ULONG Offset, ULONG Length, BOOLEAN WriteToDevice, PULONG64 Logical)
{
    SIZE_T Position = (SIZE_T)Mdl->ByteOffset + Offset;
    PPFN_NUMBER Pfn = MmGetMdlPfnArray(Mdl) + (Position >> PAGE_SHIFT);
    ULONG Alignment = Adapter ? Adapter->Alignment : KeGetRecommendedSharedDataAlignment();
    ULONG Done = 0, Part, Skip = BYTE_OFFSET(Position);
    ULONG64 Address;

    while (Done < Length)
    {
        Part = min(Length - Done, PAGE_SIZE - Skip);
        if (!WriteToDevice && ((Skip | Part) & (Alignment - 1)))
            break;
        if (!HalpDmaTranslate(Adapter, ((ULONG64)*Pfn << PAGE_SHIFT) + Skip, Part, &Address))
            break;
        if (!Done)
            *Logical = Address;
        else if (Address < *Logical || Address - *Logical != Done)
            break;
        Skip = 0;
        Done += Part;
        Pfn++;
    }
    return Done;
}

static VOID
HalpDmaPrepareRun(PHALP_DMA_RUN Run, BOOLEAN WriteToDevice)
{
    PUCHAR Address = Run->SystemVa;

    if (Run->Bounce)
    {
        Address = Run->Bounce;
        /* Preserve the untransferred tail on a short device read. */
        RtlCopyMemory(Address, Run->SystemVa, Run->Length);
    }
    HalpDmaSynchronize(Address, Run->Length, WriteToDevice, FALSE);
}

static VOID
HalpDmaCompleteRun(PHALP_DMA_RUN Run, ULONG Skip, ULONG Length, BOOLEAN WriteToDevice)
{
    PUCHAR Address = Run->Bounce ? Run->Bounce : Run->SystemVa;

    HalpDmaSynchronize(Address + Skip, Length, WriteToDevice, TRUE);
    if (!WriteToDevice && Run->Bounce)
        RtlCopyMemory(Run->SystemVa + Skip, Address + Skip, Length);
}

PHYSICAL_ADDRESS
NTAPI
IoMapTransfer(
    PADAPTER_OBJECT Adapter,
    PMDL Mdl,
    PVOID MapRegisterBase,
    PVOID CurrentVa,
    PULONG Length,
    BOOLEAN WriteToDevice)
{
    PHALP_DMA_MAP Map = MapRegisterBase;
    HALP_DMA_RUN Local, *Run;
    PHYSICAL_ADDRESS Result = {0};
    ULONG64 Logical;
    ULONG Offset, Direct, Pages, Size = *Length;
    PUCHAR SystemVa;

    *Length = 0;
    if (Map)
        Adapter = Map->Adapter;
    if (!Size || !HalpDmaOffset(Mdl, CurrentVa, &Offset))
        return Result;
    Size = min(Size, Mdl->ByteCount - Offset);
    if (Adapter)
        Size = min(Size, Adapter->MaximumLength);
    if (Map)
    {
        if (Map->Used == Map->Count || (Map->Used && Map->WriteToDevice != WriteToDevice))
            return Result;
        Size = min(Size, ((SIZE_T)(Map->Count - Map->Used) << PAGE_SHIFT) - BYTE_OFFSET(Mdl->ByteOffset + Offset));
    }

    SystemVa = MmGetSystemAddressForMdlSafe(Mdl, HighPagePriority);
    if (!Size || !SystemVa)
        return Result;
    Direct = HalpDmaDirectRun(Adapter, Mdl, Offset, Size, WriteToDevice, &Logical);
    if (Adapter && !Adapter->ScatterGather && Direct != Size)
        Direct = 0;

    Run = Map ? &Map->Runs[Map->RunCount] : &Local;
    Run->Bounce = NULL;
    if (Direct)
        Size = Direct;
    else
    {
        if (!Map)
            return Result;
        if (Adapter->ScatterGather)
            Size = min(Size, PAGE_SIZE - BYTE_OFFSET(Mdl->ByteOffset + Offset));
        Run->Bounce = Map->Buffer + ((SIZE_T)Map->BounceUsed << PAGE_SHIFT);
        if (!HalpDmaTranslate(Adapter, MmGetPhysicalAddress(Run->Bounce).QuadPart, Size, &Logical))
            return Result;
    }

    Run->Mdl = Mdl;
    Run->Offset = Offset;
    Run->Length = Size;
    Run->SystemVa = SystemVa + Offset;
    HalpDmaPrepareRun(Run, WriteToDevice);
    if (Map)
    {
        Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Mdl->ByteOffset + Offset, Size);
        if (Run->Bounce)
            Map->BounceUsed += BYTES_TO_PAGES(Size);
        Map->Used += Pages;
        Map->RunCount++;
        Map->WriteToDevice = WriteToDevice;
    }
    Result.QuadPart = Logical;
    *Length = Size;
    return Result;
}

BOOLEAN
NTAPI
IoFlushAdapterBuffers(
    PADAPTER_OBJECT Adapter,
    PMDL Mdl,
    PVOID MapRegisterBase,
    PVOID CurrentVa,
    ULONG Length,
    BOOLEAN WriteToDevice)
{
    PHALP_DMA_MAP Map = MapRegisterBase;
    PHALP_DMA_RUN Run;
    ULONG Offset, Index, Start, End, Remaining = 0;
    BOOLEAN Found = FALSE;
    PUCHAR SystemVa;

    if (!HalpDmaOffset(Mdl, CurrentVa, &Offset) || Length > Mdl->ByteCount - Offset)
        return FALSE;

    if (!Map)
    {
        SystemVa = MmGetSystemAddressForMdlSafe(Mdl, HighPagePriority);
        if (!SystemVa)
            return FALSE;
        HalpDmaSynchronize(SystemVa + Offset, Length, WriteToDevice, TRUE);
        return TRUE;
    }
    if (Map->WriteToDevice != WriteToDevice)
        return FALSE;

    for (Index = 0; Index < Map->RunCount; Index++)
    {
        Run = &Map->Runs[Index];
        if (Mdl != Run->Mdl)
        {
            Map->Runs[Remaining++] = *Run;
            continue;
        }
        Found = TRUE;
        Start = max(Offset, Run->Offset);
        End = min(Offset + Length, Run->Offset + Run->Length);
        if (Start < End)
            HalpDmaCompleteRun(Run, Start - Run->Offset, End - Start, WriteToDevice);
    }
    Map->RunCount = Remaining;
    if (!Remaining)
    {
        Map->Used = 0;
        Map->BounceUsed = 0;
    }
    return Found;
}

typedef struct _HALP_DMA_LAYOUT
{
    ULONG InitialOffset;
    ULONG Pages;
    ULONG Runs;
    ULONG BouncePages;
    ULONG ListSize;
    ULONG Size;
} HALP_DMA_LAYOUT, *PHALP_DMA_LAYOUT;

static NTSTATUS
HalpDmaLayout(
    PADAPTER_OBJECT Adapter,
    PMDL Mdl,
    PVOID CurrentVa,
    ULONG Length,
    BOOLEAN WriteToDevice,
    PHALP_DMA_LAYOUT Layout)
{
    ULONG Offset, Part, Count, Direct;
    ULONG64 Logical;
    BOOLEAN Chain;

    if (!Length)
        return STATUS_INVALID_PARAMETER;
    if (Mdl && Length > Adapter->MaximumLength)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Layout, sizeof(*Layout));
    if (!Mdl)
    {
        /* A size query can cover the entire map register capacity, including
         * alignment padding beyond the maximum length of a real transfer. */
        Count = ADDRESS_AND_SIZE_TO_SPAN_PAGES(CurrentVa, Length);
        if (Count > Adapter->Registers)
            return STATUS_INSUFFICIENT_RESOURCES;

        /* With no starting address, allow for the worst possible offset
         * within the available registers. */
        if (!CurrentVa && Count < Adapter->Registers)
            Count = ADDRESS_AND_SIZE_TO_SPAN_PAGES(PAGE_SIZE - 1, Length);
        Layout->Pages = Count;
        Layout->Runs = Layout->Pages;
    }
    else
    {
        if (!HalpDmaOffset(Mdl, CurrentVa, &Offset))
            return STATUS_INVALID_PARAMETER;
        Layout->InitialOffset = Offset;
        Chain = Length > Mdl->ByteCount - Offset;
        if (Chain && !Adapter->ScatterGather)
            Layout->BouncePages = BYTES_TO_PAGES(Length);

        while (Length)
        {
            if (!Mdl)
                return STATUS_BUFFER_TOO_SMALL;
            Part = min(Length, Mdl->ByteCount - Offset);
            if (Part)
            {
                Count = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Mdl->ByteOffset + Offset, Part);
                if (Count > Adapter->Registers - Layout->Pages)
                    return STATUS_INSUFFICIENT_RESOURCES;
                Layout->Pages += Count;
            }
            Length -= Part;
            while (Part)
            {
                Layout->Runs++;
                Direct = HalpDmaDirectRun(Adapter, Mdl, Offset, Part, WriteToDevice, &Logical);
                if (!Adapter->ScatterGather)
                {
                    if (!Chain && Direct != Part)
                        Layout->BouncePages = BYTES_TO_PAGES(Part);
                    break;
                }
                if (!Direct)
                {
                    Direct = min(Part, PAGE_SIZE - BYTE_OFFSET(Mdl->ByteOffset + Offset));
                    Layout->BouncePages++;
                }
                Part -= Direct;
                Offset += Direct;
            }
            Offset = 0;
            Mdl = Mdl->Next;
        }
    }

    Count = Adapter->ScatterGather ? Layout->Runs : 1;
    Layout->ListSize = FIELD_OFFSET(SCATTER_GATHER_LIST, Elements) + Count * sizeof(SCATTER_GATHER_ELEMENT);
    Layout->Size = Layout->ListSize + sizeof(HALP_DMA_MAP) + Layout->Runs * sizeof(HALP_DMA_RUN);
    return STATUS_SUCCESS;
}

static NTSTATUS
NTAPI
HalpCalculateScatterGatherList(
    PDMA_ADAPTER Adapter,
    PMDL Mdl,
    PVOID CurrentVa,
    ULONG Length,
    PULONG Size,
    PULONG Registers)
{
    NTSTATUS Status;
    HALP_DMA_LAYOUT Layout;

    /* Receive alignment can require more elements than a transmit. */
    Status = HalpDmaLayout((PADAPTER_OBJECT)Adapter, Mdl, CurrentVa, Length, FALSE, &Layout);
    if (NT_SUCCESS(Status))
    {
        *Size = Layout.Size;
        if (Registers)
            *Registers = Layout.Pages;
    }
    return Status;
}

static NTSTATUS
HalpDmaBuildList(
    PADAPTER_OBJECT Adapter,
    PDEVICE_OBJECT Device,
    PMDL Mdl,
    PVOID CurrentVa,
    ULONG Length,
    PDRIVER_LIST_CONTROL Routine,
    PVOID Context,
    BOOLEAN WriteToDevice,
    PSCATTER_GATHER_LIST List,
    ULONG Size)
{
    HALP_DMA_LAYOUT Layout;
    PHALP_DMA_MAP Map;
    PHALP_DMA_RUN Run;
    PSCATTER_GATHER_ELEMENT Element;
    BOOLEAN Allocate = !List;
    ULONG Offset, Part, Done = 0;
    NTSTATUS Status;
    KIRQL Irql;

    if (!Mdl)
        return STATUS_INVALID_PARAMETER;
    Status = HalpDmaLayout(Adapter, Mdl, CurrentVa, Length, WriteToDevice, &Layout);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Allocate)
    {
        List = ExAllocatePoolWithTag(NonPagedPool, Layout.Size, TAG_DMA);
        if (!List)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    else if (Size < Layout.Size)
        return STATUS_BUFFER_TOO_SMALL;

    RtlZeroMemory(List, Layout.Size);
    Map = (PHALP_DMA_MAP)((PUCHAR)List + Layout.ListSize);
    Map->Adapter = Adapter;
    Map->Count = Layout.Pages;
    Map->AllocatedList = Allocate;
    Map->WriteToDevice = WriteToDevice;
    List->Reserved = (ULONG_PTR)Map;
    if (!HalpDmaAllocatePages(Map, Layout.BouncePages))
        goto Failure;

    Offset = Layout.InitialOffset;
    Element = List->Elements;
    if (!Adapter->ScatterGather && Layout.Runs > 1)
    {
        /* Pack an MDL chain into a single device-visible interval. */
        if (!HalpDmaTranslate(
                Adapter, MmGetPhysicalAddress(Map->Buffer).QuadPart, Length, (PULONG64)&Element->Address.QuadPart))
            goto Failure;
        Element->Length = Length;
        List->NumberOfElements = 1;
        while (Done < Length)
        {
            Part = min(Length - Done, Mdl->ByteCount - Offset);
            if (Part)
            {
                Run = &Map->Runs[Map->RunCount++];
                Run->Mdl = Mdl;
                Run->Offset = Offset;
                Run->Length = Part;
                Run->SystemVa = MmGetSystemAddressForMdlSafe(Mdl, HighPagePriority);
                if (!Run->SystemVa)
                    goto Failure;
                Run->SystemVa += Offset;
                Run->Bounce = Map->Buffer + Done;
                RtlCopyMemory(Run->Bounce, Run->SystemVa, Part);
                Done += Part;
            }
            Offset = 0;
            Mdl = Mdl->Next;
        }
        HalpDmaSynchronize(Map->Buffer, Length, WriteToDevice, FALSE);
    }
    else
    {
        while (Done < Length)
        {
            Part = min(Length - Done, Mdl->ByteCount - Offset);
            if (Part)
            {
                Element->Address = IoMapTransfer(
                    Adapter, Mdl, Map, (PUCHAR)MmGetMdlVirtualAddress(Mdl) + Offset, &Part, WriteToDevice);
                if (!Part)
                    goto Failure;
                Element->Length = Part;
                List->NumberOfElements++;
                Element++;
                Done += Part;
                Offset += Part;
            }
            if (Offset == Mdl->ByteCount)
            {
                Offset = 0;
                Mdl = Mdl->Next;
            }
        }
    }

    /* The list and its mappings may be released by the callback itself. */
    KeRaiseIrql(DISPATCH_LEVEL, &Irql);
    Routine(Device, Device->CurrentIrp, List, Context);
    KeLowerIrql(Irql);
    return STATUS_SUCCESS;

Failure:
    HalpDmaFreePages(Map);
    if (Allocate)
        ExFreePoolWithTag(List, TAG_DMA);
    return STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS
NTAPI
HalpGetScatterGatherList(
    PDMA_ADAPTER Adapter,
    PDEVICE_OBJECT Device,
    PMDL Mdl,
    PVOID CurrentVa,
    ULONG Length,
    PDRIVER_LIST_CONTROL Routine,
    PVOID Context,
    BOOLEAN WriteToDevice)
{
    return HalpDmaBuildList(
        (PADAPTER_OBJECT)Adapter, Device, Mdl, CurrentVa, Length, Routine, Context, WriteToDevice, NULL, 0);
}

static NTSTATUS
NTAPI
HalpBuildScatterGatherList(
    PDMA_ADAPTER Adapter,
    PDEVICE_OBJECT Device,
    PMDL Mdl,
    PVOID CurrentVa,
    ULONG Length,
    PDRIVER_LIST_CONTROL Routine,
    PVOID Context,
    BOOLEAN WriteToDevice,
    PVOID Buffer,
    ULONG Size)
{
    if (!Buffer)
        return STATUS_INVALID_PARAMETER;
    return HalpDmaBuildList(
        (PADAPTER_OBJECT)Adapter, Device, Mdl, CurrentVa, Length, Routine, Context, WriteToDevice, Buffer, Size);
}

static VOID
HalpDmaFreeMdlChain(PMDL Mdl)
{
    PMDL Next;

    while (Mdl)
    {
        Next = Mdl->Next;
        IoFreeMdl(Mdl);
        Mdl = Next;
    }
}

static NTSTATUS
NTAPI
HalpBuildMdlFromScatterGatherList(PDMA_ADAPTER Adapter, PSCATTER_GATHER_LIST List, PMDL Original, PMDL *Target)
{
    PHALP_DMA_MAP Map = (PHALP_DMA_MAP)List->Reserved;
    PHALP_DMA_RUN Run;
    PMDL Head = NULL, *Tail = &Head;
    ULONG Index;
    PUCHAR Address;

    if (!Original || Original != Map->Runs[0].Mdl)
        return STATUS_INVALID_PARAMETER;
    if (Map->Target)
        return STATUS_NONE_MAPPED;
    if (!Map->Buffer && !Map->Runs[0].Offset && !Original->Next &&
        Original->ByteCount == Map->Runs[Map->RunCount - 1].Offset + Map->Runs[Map->RunCount - 1].Length)
    {
        *Target = Original;
        return STATUS_SUCCESS;
    }

    for (Index = 0; Index < Map->RunCount; Index++)
    {
        Run = &Map->Runs[Index];
        Address = Run->Bounce ? Run->Bounce : (PUCHAR)MmGetMdlVirtualAddress(Run->Mdl) + Run->Offset;
        *Tail = IoAllocateMdl(Address, Run->Length, FALSE, FALSE, NULL);
        if (!*Tail)
        {
            HalpDmaFreeMdlChain(Head);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (Run->Bounce)
            MmBuildMdlForNonPagedPool(*Tail);
        else
            IoBuildPartialMdl(Run->Mdl, *Tail, Address, Run->Length);
        Tail = &(*Tail)->Next;
    }
    *Target = Map->Target = Head;
    return STATUS_SUCCESS;
}

static VOID
NTAPI
HalpPutScatterGatherList(PDMA_ADAPTER Adapter, PSCATTER_GATHER_LIST List, BOOLEAN WriteToDevice)
{
    PHALP_DMA_MAP Map = (PHALP_DMA_MAP)List->Reserved;
    ULONG Index;

    HalpDmaFreeMdlChain(Map->Target);
    for (Index = 0; Index < Map->RunCount; Index++)
        HalpDmaCompleteRun(&Map->Runs[Index], 0, Map->Runs[Index].Length, Map->WriteToDevice);
    HalpDmaFreePages(Map);
    if (Map->AllocatedList)
        ExFreePoolWithTag(List, TAG_DMA);
}

static DMA_OPERATIONS HalpDmaOperations = {
    .Size = FIELD_OFFSET(DMA_OPERATIONS, GetDmaAdapterInfo),
    .PutDmaAdapter = (PPUT_DMA_ADAPTER)HalPutDmaAdapter,
    .AllocateCommonBuffer = (PALLOCATE_COMMON_BUFFER)HalAllocateCommonBuffer,
    .FreeCommonBuffer = (PFREE_COMMON_BUFFER)HalFreeCommonBuffer,
    .AllocateAdapterChannel = HalpAllocateAdapterChannel,
    .FlushAdapterBuffers = (PFLUSH_ADAPTER_BUFFERS)IoFlushAdapterBuffers,
    .FreeAdapterChannel = (PFREE_ADAPTER_CHANNEL)IoFreeAdapterChannel,
    .FreeMapRegisters = (PFREE_MAP_REGISTERS)IoFreeMapRegisters,
    .MapTransfer = (PMAP_TRANSFER)IoMapTransfer,
    .GetDmaAlignment = HalpDmaAlignment,
    /* ReadDmaCounter applies only to system DMA controllers. */
    .GetScatterGatherList = HalpGetScatterGatherList,
    .PutScatterGatherList = HalpPutScatterGatherList,
    .CalculateScatterGatherList = HalpCalculateScatterGatherList,
    .BuildScatterGatherList = HalpBuildScatterGatherList,
    .BuildMdlFromScatterGatherList = HalpBuildMdlFromScatterGatherList};

VOID
HalpInitializeDma(VOID)
{
    RtlCopyMemory(&HalpDmaOperationsV1, &HalpDmaOperations, FIELD_OFFSET(DMA_OPERATIONS, CalculateScatterGatherList));
    HalpDmaOperationsV1.Size = FIELD_OFFSET(DMA_OPERATIONS, CalculateScatterGatherList);
    HalGetDmaAdapter = HalpGetDmaAdapter;
}
