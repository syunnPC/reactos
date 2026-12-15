/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 kernel debugger machine state
 */

#include <ntoskrnl.h>

typedef ULONG(NTAPI *PKD_BUS_DATA)(BUS_DATA_TYPE, ULONG, ULONG, PVOID, ULONG, ULONG);
static PKD_BUS_DATA KdpReadBus, KdpWriteBus;

CODE_SEG("INIT")
VOID
KdpArm64Initialize(
    _In_ PVOID HalBase)
{
    KdpReadBus = RtlFindExportedRoutineByName(HalBase, "HalGetBusDataByOffset");
    KdpWriteBus = RtlFindExportedRoutineByName(HalBase, "HalSetBusDataByOffset");
}

VOID
NTAPI
KdpGetStateChange(PDBGKD_MANIPULATE_STATE64 State, PCONTEXT Context)
{
    if (NT_SUCCESS(State->u.Continue2.ContinueStatus) && State->u.Continue2.ControlSet.CurrentSymbolStart != 1)
    {
        KdpCurrentSymbolStart = State->u.Continue2.ControlSet.CurrentSymbolStart;
        KdpCurrentSymbolEnd = State->u.Continue2.ControlSet.CurrentSymbolEnd;
    }
}

VOID
NTAPI
KdpSetContextState(PDBGKD_ANY_WAIT_STATE_CHANGE State, PCONTEXT Context)
{
    State->ControlReport.Bvr = Context->Bvr[0];
    State->ControlReport.Wvr = Context->Wvr[0];
}

NTSTATUS
NTAPI
KdpSysReadControlSpace(ULONG Processor, ULONG64 Address, PVOID Buffer, ULONG Length, PULONG ActualLength)
{
    PKPRCB Prcb;
    PKIPCR Pcr;
    PVOID Source;
    ULONG Size = sizeof(PVOID);

    *ActualLength = 0;
    if (Processor >= KeNumberProcessors)
        return STATUS_INVALID_PARAMETER;
    Prcb = KiProcessorBlock[Processor];
    Pcr = CONTAINING_RECORD(Prcb, KIPCR, Prcb);
    switch (Address)
    {
        case 0:
            Source = &Pcr;
            break;
        case 1:
            Source = &Prcb;
            break;
        case 2:
            Source = &Prcb->ProcessorState.SpecialRegisters;
            Size = sizeof(KSPECIAL_REGISTERS);
            break;
        case 3:
            Source = &Prcb->CurrentThread;
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }
    *ActualLength = min(Length, Size);
    RtlCopyMemory(Buffer, Source, *ActualLength);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdpSysWriteControlSpace(ULONG Processor, ULONG64 Address, PVOID Buffer, ULONG Length, PULONG ActualLength)
{
    *ActualLength = 0;
    if (Processor >= KeNumberProcessors || Address != 2)
        return STATUS_INVALID_PARAMETER;
    *ActualLength = min(Length, sizeof(KSPECIAL_REGISTERS));
    RtlCopyMemory(&KiProcessorBlock[Processor]->ProcessorState.SpecialRegisters, Buffer, *ActualLength);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdpSysReadBusData(
    BUS_DATA_TYPE Type,
    ULONG Bus,
    ULONG Slot,
    ULONG Offset,
    PVOID Buffer,
    ULONG Length,
    PULONG ActualLength)
{
    *ActualLength = KdpReadBus ? KdpReadBus(Type, Bus, Slot, Buffer, Offset, Length) : 0;
    return *ActualLength ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

NTSTATUS
NTAPI
KdpSysWriteBusData(
    BUS_DATA_TYPE Type,
    ULONG Bus,
    ULONG Slot,
    ULONG Offset,
    PVOID Buffer,
    ULONG Length,
    PULONG ActualLength)
{
    *ActualLength = KdpWriteBus ? KdpWriteBus(Type, Bus, Slot, Buffer, Offset, Length) : 0;
    return *ActualLength ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static
NTSTATUS
KdpAccessIoSpace(
    INTERFACE_TYPE Interface,
    ULONG Bus,
    ULONG Space,
    ULONG64 Address,
    PVOID Buffer,
    ULONG Size,
    PULONG Actual,
    ULONG Flags)
{
    PHYSICAL_ADDRESS BusAddress, PhysicalAddress;

    *Actual = 0;
    if ((Size != 1 && Size != 2 && Size != 4 && Size != 8) || (Address & (Size - 1)))
        return STATUS_INVALID_PARAMETER;
    BusAddress.QuadPart = Address;
    if (!HalTranslateBusAddress(Interface, Bus, BusAddress, &Space, &PhysicalAddress) || Space)
        return STATUS_NO_SUCH_DEVICE;

    return KdpCopyMemoryChunks(
        PhysicalAddress.QuadPart, Buffer, Size, Size, MMDBG_COPY_PHYSICAL | MMDBG_COPY_UNCACHED | Flags, Actual);
}

NTSTATUS
NTAPI
KdpSysReadIoSpace(
    INTERFACE_TYPE Interface,
    ULONG Bus,
    ULONG Space,
    ULONG64 Address,
    PVOID Buffer,
    ULONG Size,
    PULONG Actual)
{
    return KdpAccessIoSpace(Interface, Bus, Space, Address, Buffer, Size, Actual, 0);
}

NTSTATUS
NTAPI
KdpSysWriteIoSpace(
    INTERFACE_TYPE Interface,
    ULONG Bus,
    ULONG Space,
    ULONG64 Address,
    PVOID Buffer,
    ULONG Size,
    PULONG Actual)
{
    return KdpAccessIoSpace(Interface, Bus, Space, Address, Buffer, Size, Actual, MMDBG_COPY_WRITE);
}

NTSTATUS
NTAPI
KdpAllowDisable(VOID)
{
    ULONG Cpu, Index;
    PKSPECIAL_REGISTERS Registers;

    for (Cpu = 0; Cpu < KeNumberProcessors; Cpu++)
    {
        Registers = &KiProcessorBlock[Cpu]->ProcessorState.SpecialRegisters;
        for (Index = 0; Index < RTL_NUMBER_OF(Registers->KernelBcr); Index++)
            if (Registers->KernelBcr[Index] & 1)
                return STATUS_ACCESS_DENIED;
        for (Index = 0; Index < RTL_NUMBER_OF(Registers->KernelWcr); Index++)
            if (Registers->KernelWcr[Index] & 1)
                return STATUS_ACCESS_DENIED;
    }
    return STATUS_SUCCESS;
}
