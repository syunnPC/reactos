/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     SAL PCI configuration space access
 */

#include "hal.h"
#include "pci.h"

static KSPIN_LOCK HalpPciConfigLock;

static ULONG
HalpPciConfig(ULONG Bus, ULONG Slot, PUCHAR Buffer, ULONG Offset, ULONG Length, BOOLEAN Write)
{
    ULONG Done = 0, Width, Value;
    ULONG64 Address;
    BOOLEAN Extended;
    HALP_RESULT Result;
    PCI_SLOT_NUMBER Number;

    if (Offset >= 4096 || Bus > 0xFFFFFF || Slot > 0xFF)
        return 0;
    Number.u.AsULONG = Slot;
    Length = min(Length, 4096 - Offset);
    while (Done < Length)
    {
        Width = (Offset & 1) || Length - Done == 1 ? 1 : (Offset & 2) || Length - Done < 4 ? 2 : 4;

        Extended = Offset >= 256 || Bus > 0xFFFF;
        Address = ((ULONG64)Bus << 8) | (Number.u.bits.DeviceNumber << 3) | Number.u.bits.FunctionNumber;
        Address = (Address << (Extended ? 12 : 8)) | Offset;
        if (Write)
        {
            Value = 0;
            RtlCopyMemory(&Value, Buffer + Done, Width);
            Result = HalpCallSal(SAL_PCI_CONFIG_WRITE, Address, Width, Value, Extended);
        }
        else
        {
            Result = HalpCallSal(SAL_PCI_CONFIG_READ, Address, Width, Extended, 0);
        }
        if (Result.Status < 0)
            break;
        if (!Write)
        {
            RtlCopyMemory(Buffer + Done, &Result.Value, Width);
            if (!Offset && Width >= 2 && (USHORT)Result.Value == PCI_INVALID_VENDORID)
                return sizeof(USHORT);
        }
        Offset += Width;
        Done += Width;
    }
    return Done;
}

BOOLEAN
HalpPciTransfer(PHALP_PCI_CONFIG Config, ULONG Offset, PVOID Buffer, ULONG Length, BOOLEAN Write)
{
    return HalpPciConfig(Config->Bus, Config->Slot, Buffer, Offset, Length, Write) == Length;
}

NTSTATUS
HalpPciOpen(PHALP_PCI_CONFIG Config, PHALP_PCI_BUS Bus, ULONG Slot, PPCI_COMMON_HEADER Header)
{
    ULONG Length;

    Config->Bus = Bus->Number;
    Config->Slot = Slot;
    Config->Mask = HalpAcquireLock(&HalpPciConfigLock);
    Length = HalpPciConfig(Bus->Number, Slot, (PUCHAR)Header, 0, sizeof(*Header), FALSE);
    if (Length != sizeof(*Header))
    {
        HalpPciClose(Config);
        return Length <= sizeof(USHORT) ? STATUS_NO_SUCH_DEVICE : STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

VOID
HalpPciClose(PHALP_PCI_CONFIG Config)
{
    HalpReleaseLock(&HalpPciConfigLock, Config->Mask);
}

ULONG
NTAPI
HalGetBusDataByOffset(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length)
{
    const ULONG Line = FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine);
    PHALP_PCI_BUS PciBus;
    ULONG Count, Interrupt;
    ULONG64 Mask;
    UCHAR Pin;
    PUCHAR Data = Buffer;

    if (Type != PCIConfiguration)
        return 0;

    Mask = HalpAcquireLock(&HalpPciConfigLock);
    Count = HalpPciConfig(Bus, Slot, Buffer, Offset, Length, FALSE);
    if (Offset <= Line && Count > Line - Offset)
    {
        PciBus = HalpPciFindBus(Bus);
        if (Count > Line + 1 - Offset)
            Pin = Data[Line + 1 - Offset];
        else if (!HalpPciConfig(Bus, Slot, &Pin, Line + 1, 1, FALSE))
            Pin = 0;
        if (PciBus && Pin)
        {
            Interrupt = HalpPciInterrupt(PciBus, Slot, Pin, Data[Line - Offset]);
            if (Interrupt)
                Data[Line - Offset] = min(Interrupt, 0xff);
        }
    }
    HalpReleaseLock(&HalpPciConfigLock, Mask);
    return Count;
}

ULONG
NTAPI
HalSetBusDataByOffset(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length)
{
    ULONG Count;
    ULONG64 Mask;

    if (Type != PCIConfiguration)
        return 0;
    Mask = HalpAcquireLock(&HalpPciConfigLock);
    Count = HalpPciConfig(Bus, Slot, Buffer, Offset, Length, TRUE);
    HalpReleaseLock(&HalpPciConfigLock, Mask);
    return Count;
}

ULONG
NTAPI
HalGetBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Length)
{
    return HalGetBusDataByOffset(Type, Bus, Slot, Buffer, 0, Length);
}

ULONG
NTAPI
HalSetBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Length)
{
    return HalSetBusDataByOffset(Type, Bus, Slot, Buffer, 0, Length);
}
