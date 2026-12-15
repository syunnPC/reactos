/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Local SAPIC, I/O SAPIC routing and interrupt dispatch
 */

#include "hal.h"
#include "pci.h"

#define SAPIC_VERSION 1
#define SAPIC_RTE(Pin) (0x10 + 2 * (Pin))
#define SAPIC_ACTIVE_LOW (1UL << 13)
#define SAPIC_LEVEL (1UL << 15)
#define FIRST_VECTOR HALP_VECTOR(DEVICE_LEVEL_BASE)
#define END_VECTOR HALP_VECTOR(PC_LEVEL)

typedef struct _HALP_SAPIC
{
    ULONG64 Address;
    ULONG Base;
    ULONG Count;
} HALP_SAPIC, *PHALP_SAPIC;

typedef struct _HALP_ROUTE
{
    PHALP_SAPIC Controller;
    ULONG Pin;
    USHORT Flags;
    BOOLEAN Level;
} HALP_ROUTE, *PHALP_ROUTE;

ULONG HalpLocalId[MAXIMUM_PROCESSORS];
ULONG64 HalpInterruptBlock;

static HALP_SAPIC HalpControllers[256];
static HALP_ROUTE HalpRoutes[END_VECTOR];
static KSPIN_LOCK HalpSapicLock;
static struct
{
    BOOLEAN Present;
    ULONG Gsi;
    USHORT Flags;
} HalpOverrides[16];

static ULONG
HalpReadSapic(PHALP_SAPIC Controller, ULONG Index)
{
    volatile ULONG *Base = HalpMmio(Controller->Address);

    Base[0] = Index;
    __mf();
    return Base[0x10 / sizeof(ULONG)];
}

static VOID
HalpWriteSapic(PHALP_SAPIC Controller, ULONG Index, ULONG Value)
{
    volatile ULONG *Base = HalpMmio(Controller->Address);

    Base[0] = Index;
    __mf();
    Base[0x10 / sizeof(ULONG)] = Value;
    __mf();
}

BOOLEAN
HalpAddIoSapic(UCHAR Id, ULONG64 Address, ULONG Gsi)
{
    PHALP_SAPIC Controller = &HalpControllers[Id];
    ULONG Version;

    if (!Address || Controller->Count)
        return FALSE;
    Controller->Address = Address;
    Controller->Base = Gsi;
    Version = HalpReadSapic(Controller, SAPIC_VERSION);
    if (Version == MAXULONG)
        return FALSE;
    Controller->Count = ((Version >> 16) & 0xFF) + 1;
    return TRUE;
}

VOID
HalpOverrideIrq(UCHAR Irq, ULONG Gsi, USHORT Flags)
{
    if (Irq < RTL_NUMBER_OF(HalpOverrides))
    {
        HalpOverrides[Irq].Gsi = Gsi;
        HalpOverrides[Irq].Flags = Flags;
        HalpOverrides[Irq].Present = TRUE;
    }
}

static PHALP_SAPIC
HalpFindIoSapic(ULONG Gsi)
{
    PHALP_SAPIC Controller;
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(HalpControllers); ++Index)
    {
        Controller = &HalpControllers[Index];
        if (Gsi >= Controller->Base && Gsi - Controller->Base < Controller->Count)
            return Controller;
    }
    return NULL;
}

BOOLEAN
HalpPciValidInterrupt(ULONG Interrupt)
{
    return HalpFindIoSapic(Interrupt) != NULL;
}

ULONG
NTAPI
HalGetInterruptVector(
    INTERFACE_TYPE InterfaceType,
    ULONG BusNumber,
    ULONG BusInterruptLevel,
    ULONG BusInterruptVector,
    PKIRQL Irql,
    PKAFFINITY Affinity)
{
    ULONG Gsi = BusInterruptVector ? BusInterruptVector : BusInterruptLevel;
    USHORT Flags = InterfaceType == PCIBus ? 0xF : 0;
    PHALP_SAPIC Controller;
    PHALP_ROUTE Route;
    ULONG Vector, Pin;
    ULONG64 Psr;

    if ((InterfaceType == Isa || InterfaceType == Eisa) && Gsi < RTL_NUMBER_OF(HalpOverrides) &&
        HalpOverrides[Gsi].Present)
    {
        Flags = HalpOverrides[Gsi].Flags;
        Gsi = HalpOverrides[Gsi].Gsi;
    }

    Controller = HalpFindIoSapic(Gsi);
    if (!Controller)
        return 0;

    Pin = Gsi - Controller->Base;
    Psr = HalpAcquireLock(&HalpSapicLock);
    for (Vector = FIRST_VECTOR; Vector < END_VECTOR; ++Vector)
    {
        Route = &HalpRoutes[Vector];
        if (Route->Controller == Controller && Route->Pin == Pin)
            break;

        if (!Route->Controller)
        {
            Route->Pin = Pin;
            Route->Flags = Flags;
            Route->Controller = Controller;
            break;
        }
    }
    HalpReleaseLock(&HalpSapicLock, Psr);
    if (Vector == END_VECTOR)
        return 0;

    *Irql = Vector >> 4;
    *Affinity = 1;
    return Vector;
}

BOOLEAN
NTAPI
HalEnableSystemInterrupt(ULONG Vector, KIRQL Irql, KINTERRUPT_MODE Mode)
{
    PHALP_ROUTE Route;
    ULONG Index, Value = Vector;
    ULONG64 Psr;

    if (Vector < FIRST_VECTOR || Vector >= END_VECTOR || Irql != Vector >> 4)
        return FALSE;

    Route = &HalpRoutes[Vector];
    if (!Route->Controller)
        return FALSE;

    if ((Route->Flags & 3) == 3)
        Value |= SAPIC_ACTIVE_LOW;
    if ((Route->Flags & 12) == 12 || (!(Route->Flags & 12) && Mode == LevelSensitive))
        Value |= SAPIC_LEVEL;

    Index = SAPIC_RTE(Route->Pin);
    Psr = HalpAcquireLock(&HalpSapicLock);
    Route->Level = (Value & SAPIC_LEVEL) != 0;
    HalpWriteSapic(Route->Controller, Index, Value | HALP_MASKED);
    HalpWriteSapic(Route->Controller, Index + 1, HalpLocalId[KeGetCurrentProcessorNumber()]);
    HalpWriteSapic(Route->Controller, Index, Value);
    HalpReleaseLock(&HalpSapicLock, Psr);
    return TRUE;
}

VOID
NTAPI
HalDisableSystemInterrupt(ULONG Vector, KIRQL Irql)
{
    PHALP_ROUTE Route;
    ULONG Index, Value;
    ULONG64 Psr;

    if (Vector < FIRST_VECTOR || Vector >= END_VECTOR || Irql != Vector >> 4)
        return;

    Route = &HalpRoutes[Vector];
    if (!Route->Controller)
        return;

    Index = SAPIC_RTE(Route->Pin);
    Psr = HalpAcquireLock(&HalpSapicLock);
    Value = HalpReadSapic(Route->Controller, Index);
    HalpWriteSapic(Route->Controller, Index, Value | HALP_MASKED);
    HalpReleaseLock(&HalpSapicLock, Psr);
}

VOID
HalpSendInterrupt(ULONG Processor, ULONG Vector)
{
    ULONG Offset = HalpLocalId[Processor] >> 12;

    __mf();
    *(volatile ULONG64 *)HalpMmio(HalpInterruptBlock + Offset) = Vector;
    __mf();
}

VOID
NTAPI
HalRequestIpi(KAFFINITY TargetSet)
{
    ULONG Processor;

    for (Processor = 0; TargetSet; TargetSet >>= 1, Processor++)
    {
        if (TargetSet & 1)
            HalpSendInterrupt(Processor, HALP_IPI_VECTOR);
    }
}

static VOID
HalpDeviceInterrupt(ULONG Vector, PKTRAP_FRAME TrapFrame)
{
    PHALP_ROUTE Route = &HalpRoutes[Vector];
    PKINTERRUPT First = KeGetCurrentPrcb()->InterruptObject[Vector];
    PKINTERRUPT Interrupt = First;
    BOOLEAN Handled;

    if (!First)
    {
        HalDisableSystemInterrupt(Vector, Vector >> 4);
    }
    else
    {
        do
        {
            HalpSetIrql(Interrupt->SynchronizeIrql);
            HalpRestoreInterrupts(PSR_I);
            while (__atomic_exchange_n(Interrupt->ActualLock, 1, __ATOMIC_ACQUIRE))
                YieldProcessor();

            Interrupt->TrapFrame = TrapFrame;
            Handled = Interrupt->ServiceRoutine(Interrupt, Interrupt->ServiceContext);
            Interrupt->TrapFrame = NULL;
            __atomic_store_n(Interrupt->ActualLock, 0, __ATOMIC_RELEASE);
            HalpMaskInterrupts();
            if (Handled && Interrupt->Mode == LevelSensitive)
                break;

            Interrupt = CONTAINING_RECORD(Interrupt->InterruptListEntry.Flink, KINTERRUPT, InterruptListEntry);
        } while (Interrupt != First);
    }

    /* The local EOI does not clear the remote IRR in a level-triggered RTE. */
    if (Route->Level)
    {
        __mf();
        *(volatile ULONG *)HalpMmio(Route->Controller->Address + 0x40) = Vector;
        __mf();
    }
}

VOID
NTAPI
HalpDispatchInterrupt(ULONG Vector, PKTRAP_FRAME TrapFrame)
{
    KIRQL OldIrql = KeGetCurrentIrql();
    KIRQL Irql = Vector >> 4;

    TrapFrame->OldIrql = OldIrql;
    KeGetCurrentPrcb()->InterruptCount++;
    HalpSetIrql(Irql);

    switch (Vector)
    {
        case HALP_VECTOR(APC_LEVEL):
        case HALP_VECTOR(DISPATCH_LEVEL):
            if (HalpProcessorData()->Pending & (1UL << Irql))
            {
                HalClearSoftwareInterrupt(Irql);
                HalpRestoreInterrupts(PSR_I);
                if (Irql == DISPATCH_LEVEL)
                    KiDispatchInterrupt();
                else
                    KiDeliverApc(TrapFrame->PreviousMode, (PKEXCEPTION_FRAME)TrapFrame - 1, TrapFrame);
                HalpMaskInterrupts();
            }
            break;
        case HALP_TIMER_VECTOR:
            HalpClockInterrupt(TrapFrame, OldIrql);
            break;
        case HALP_IPI_VECTOR:
            KiIpiServiceRoutine(TrapFrame, (PKEXCEPTION_FRAME)TrapFrame - 1);
            break;
        default:
            if (Vector >= FIRST_VECTOR && Vector < END_VECTOR)
                HalpDeviceInterrupt(Vector, TrapFrame);
            break;
    }
    HalpSetIrql(OldIrql);
}

VOID
NTAPI
HalReportResourceUsage(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"IA-64 Hardware Abstraction Layer");
    PCM_RESOURCE_LIST Raw, Translated;
    PCM_PARTIAL_RESOURCE_LIST List;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Index, Count = 2, Size;

    /* Reserve the processor interrupt block, I/O controllers and local timer. */
    for (Index = 0; Index < RTL_NUMBER_OF(HalpControllers); ++Index)
    {
        if (HalpControllers[Index].Count)
            ++Count;
    }

    Size = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) + Count * sizeof(*Descriptor);
    Raw = ExAllocatePoolWithTag(PagedPool, 2 * Size, 'srAH');
    if (!Raw)
        return;
    RtlZeroMemory(Raw, Size);
    Raw->Count = 1;
    Raw->List[0].InterfaceType = Internal;
    List = &Raw->List[0].PartialResourceList;
    List->Version = List->Revision = 1;
    List->Count = Count;

    Descriptor = List->PartialDescriptors;
    Descriptor->Type = CmResourceTypeMemory;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Descriptor->u.Memory.Start.QuadPart = HalpInterruptBlock;
    Descriptor->u.Memory.Length = 0x200000;
    for (Index = 0; Index < RTL_NUMBER_OF(HalpControllers); ++Index)
    {
        if (!HalpControllers[Index].Count)
            continue;
        ++Descriptor;
        *Descriptor = List->PartialDescriptors[0];
        Descriptor->u.Memory.Start.QuadPart = HalpControllers[Index].Address;
        Descriptor->u.Memory.Length = 0x1000;
    }

    ++Descriptor;
    Descriptor->Type = CmResourceTypeInterrupt;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_INTERRUPT_LATCHED;
    Descriptor->u.Interrupt.Level = Descriptor->u.Interrupt.Vector = HALP_TIMER_VECTOR;
    Descriptor->u.Interrupt.Affinity = (KAFFINITY)-1;

    Translated = (PCM_RESOURCE_LIST)((PUCHAR)Raw + Size);
    RtlCopyMemory(Translated, Raw, Size);
    Translated->List[0].PartialResourceList.PartialDescriptors[Count - 1].u.Interrupt.Level = CLOCK_LEVEL;
    IoReportHalResourceUsage(&Name, Raw, Translated, Size);
    ExFreePoolWithTag(Raw, 'srAH');
}
