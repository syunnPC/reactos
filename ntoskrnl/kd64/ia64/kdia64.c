/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 kernel debugger machine state
 */

#include <ntoskrnl.h>

NTSTATUS
KdpCopyBreakpoint(
    _In_ ULONG_PTR Address,
    _Inout_ KD_BREAKPOINT_TYPE *Content,
    _In_ BOOLEAN Write)
{
    ULONG_PTR Base = Address & ~15ULL;
    ULONG Slot = Address & 15;
    ULONG Shift, Width;
    KD_BREAKPOINT_TYPE Bundle, Mask;
    NTSTATUS Status;

    if (Slot > 2)
        return STATUS_INVALID_PARAMETER;
    Status = KdpCopyMemoryChunks(Base, &Bundle, sizeof(Bundle), 0, MMDBG_COPY_UNSAFE, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    /* An MLX bundle combines the final two slots into one long instruction. */
    Width = 41;
    if (Slot && (Bundle & 0x1E) == 4)
    {
        Slot = 1;
        Width = 82;
    }
    Shift = 5 + 41 * Slot;
    Mask = (((KD_BREAKPOINT_TYPE)1 << Width) - 1) << Shift;
    if (!Write)
    {
        *Content = (Bundle & Mask) >> Shift;
        return STATUS_SUCCESS;
    }

    Bundle = (Bundle & ~Mask) | ((*Content << Shift) & Mask);
    Status = KdpCopyMemoryChunks(Base, &Bundle, sizeof(Bundle), 0, MMDBG_COPY_UNSAFE | MMDBG_COPY_WRITE, NULL);
    if (NT_SUCCESS(Status))
        KeSweepICache((PVOID)Base, sizeof(Bundle));
    return Status;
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
    /* The KD program counter includes RI, but the stream starts at the bundle. */
    KdpCopyMemoryChunks(
        Context->StIIP, State->ControlReport.InstructionStream, sizeof(State->ControlReport.InstructionStream), 0,
        MMDBG_COPY_UNSAFE, &State->ControlReport.InstructionCount);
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
    *ActualLength = HalGetBusDataByOffset(Type, Bus, Slot, Buffer, Offset, Length);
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
    *ActualLength = HalSetBusDataByOffset(Type, Bus, Slot, Buffer, Offset, Length);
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
    if (!HalTranslateBusAddress(Interface, Bus, BusAddress, &Space, &PhysicalAddress))
        return STATUS_NO_SUCH_DEVICE;

    if (Space)
    {
        PVOID Port = (PVOID)(ULONG_PTR)PhysicalAddress.QuadPart;
        switch (Size)
        {
            case 1:
                if (Flags & MMDBG_COPY_WRITE)
                    WRITE_PORT_UCHAR(Port, *(PUCHAR)Buffer);
                else
                    *(PUCHAR)Buffer = READ_PORT_UCHAR(Port);
                break;
            case 2:
                if (Flags & MMDBG_COPY_WRITE)
                    WRITE_PORT_USHORT(Port, *(PUSHORT)Buffer);
                else
                    *(PUSHORT)Buffer = READ_PORT_USHORT(Port);
                break;
            case 4:
                if (Flags & MMDBG_COPY_WRITE)
                    WRITE_PORT_ULONG(Port, *(PULONG)Buffer);
                else
                    *(PULONG)Buffer = READ_PORT_ULONG(Port);
                break;
            default:
                return STATUS_INVALID_PARAMETER;
        }
        *Actual = Size;
        return STATUS_SUCCESS;
    }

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
    ULONG Cpu;

    for (Cpu = 0; Cpu < KeNumberProcessors; Cpu++)
    {
        if (KiProcessorBlock[Cpu]->ProcessorState.ContextFrame.StIPSR & (1ULL << 24))
            return STATUS_ACCESS_DENIED;
    }
    return STATUS_SUCCESS;
}
