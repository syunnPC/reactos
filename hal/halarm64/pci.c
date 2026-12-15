/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI Express configuration space and bus address translation
 */

#include "hal.h"
#include "pci.h"

static BOOLEAN HalpPciConfigLock;

static ULONG64
HalpPciLock(VOID)
{
    ULONG64 Mask = HalpMaskInterrupts();

    while (__atomic_test_and_set(&HalpPciConfigLock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    return Mask;
}

static VOID
HalpPciUnlock(ULONG64 Mask)
{
    __atomic_clear(&HalpPciConfigLock, __ATOMIC_RELEASE);
    HalpRestoreInterrupts(Mask);
}

volatile PCI_COMMON_HEADER *
HalpPciMap(PHALP_PCI_BUS Bus, ULONG Slot)
{
    ULONG64 Address = Bus->Ecam + (PCI_DEVFN(Slot) << PAGE_SHIFT);

    return HalpMapPhysical(Address, PCI_EXTENDED_CONFIG_LENGTH, TRUE);
}

VOID
HalpPciUnmap(volatile PCI_COMMON_HEADER *Config)
{
    __asm__ volatile("dsb sy" ::: "memory");
    HalpUnmapPhysical((PVOID)Config, PCI_EXTENDED_CONFIG_LENGTH);
}

BOOLEAN
HalpPciValidInterrupt(ULONG Interrupt)
{
    return Interrupt >= 32 && Interrupt < 1020;
}

/* Never widen a request across an adjacent register (e.g. W1C status). */
static VOID
HalpPciCopy(volatile UCHAR *Address, PUCHAR Buffer, ULONG Length, BOOLEAN Write)
{
    ULONG Dword, Width;
    USHORT Word;

    while (Length)
    {
        if (!((ULONG_PTR)Address & 3) && Length >= sizeof(Dword))
        {
            Width = sizeof(Dword);
            if (Write)
            {
                RtlCopyMemory(&Dword, Buffer, Width);
                *(volatile ULONG *)Address = Dword;
            }
            else
            {
                Dword = *(volatile ULONG *)Address;
                RtlCopyMemory(Buffer, &Dword, Width);
            }
        }
        else if (!((ULONG_PTR)Address & 1) && Length >= sizeof(Word))
        {
            Width = sizeof(Word);
            if (Write)
            {
                RtlCopyMemory(&Word, Buffer, Width);
                *(volatile USHORT *)Address = Word;
            }
            else
            {
                Word = *(volatile USHORT *)Address;
                RtlCopyMemory(Buffer, &Word, Width);
            }
        }
        else
        {
            Width = 1;
            if (Write)
                *Address = *Buffer;
            else
                *Buffer = *Address;
        }
        Buffer += Width;
        Address += Width;
        Length -= Width;
    }
}

NTSTATUS
HalpPciOpen(PHALP_PCI_CONFIG Config, PHALP_PCI_BUS Bus, ULONG Slot, PPCI_COMMON_HEADER Header)
{
    Config->Mask = HalpPciLock();
    Config->Registers = HalpPciMap(Bus, Slot);
    if (!Config->Registers)
    {
        HalpPciUnlock(Config->Mask);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    HalpPciCopy((volatile UCHAR *)Config->Registers, (PUCHAR)Header, sizeof(*Header), FALSE);
    return STATUS_SUCCESS;
}

VOID
HalpPciClose(PHALP_PCI_CONFIG Config)
{
    HalpPciUnmap(Config->Registers);
    HalpPciUnlock(Config->Mask);
}

BOOLEAN
HalpPciTransfer(PHALP_PCI_CONFIG Config, ULONG Offset, PVOID Buffer, ULONG Length, BOOLEAN Write)
{
    HalpPciCopy((volatile UCHAR *)Config->Registers + Offset, Buffer, Length, Write);
    return TRUE;
}

static ULONG
HalpPciAccess(BUS_DATA_TYPE Type, ULONG Number, ULONG Slot, PUCHAR Buffer, ULONG Offset, ULONG Length, BOOLEAN Write)
{
    PHALP_PCI_BUS Bus;
    volatile PCI_COMMON_HEADER *Config;
    ULONG64 Mask;
    ULONG Interrupt, Count = 0;
    const ULONG Line = FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.InterruptLine);

    if (Type != PCIConfiguration || Slot > 0xff || !Length || Offset >= PCI_EXTENDED_CONFIG_LENGTH)
        return 0;
    Bus = HalpPciFindBus(Number);
    if (!Bus)
        return 0;

    Length = min(Length, PCI_EXTENDED_CONFIG_LENGTH - Offset);
    Mask = HalpPciLock();
    Config = HalpPciMap(Bus, Slot);
    if (Config)
    {
        USHORT Vendor = Config->VendorID;
        if (!Vendor || Vendor == PCI_INVALID_VENDORID)
        {
            if (!Write && Offset < sizeof(Vendor))
            {
                Count = min(Length, sizeof(Vendor) - Offset);
                RtlFillMemory(Buffer, Count, 0xff);
            }
        }
        else if (
            !Write || Offset >= sizeof(PCI_COMMON_CONFIG) ||
            (Config->HeaderType & ~PCI_MULTIFUNCTION) != PCI_BRIDGE_TYPE)
        {
            HalpPciCopy((volatile UCHAR *)Config + Offset, Buffer, Length, Write);
            Count = Length;
            if (!Write && Offset <= Line && Offset + Length > Line)
            {
                Interrupt = HalpPciInterrupt(Bus, Slot, Config->u.type0.InterruptPin, Buffer[Line - Offset]);
                if (Interrupt)
                    Buffer[Line - Offset] = Interrupt < 0xff ? Interrupt : 0xff;
            }
        }
        HalpPciUnmap(Config);
    }
    HalpPciUnlock(Mask);
    return Count;
}

ULONG
NTAPI
HalGetBusDataByOffset(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length)
{
    return HalpPciAccess(Type, Bus, Slot, Buffer, Offset, Length, FALSE);
}

ULONG
NTAPI
HalGetBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Length)
{
    return HalGetBusDataByOffset(Type, Bus, Slot, Buffer, 0, Length);
}

ULONG
NTAPI
HalSetBusDataByOffset(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length)
{
    return HalpPciAccess(Type, Bus, Slot, Buffer, Offset, Length, TRUE);
}

ULONG
NTAPI
HalSetBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Length)
{
    return HalSetBusDataByOffset(Type, Bus, Slot, Buffer, 0, Length);
}

BOOLEAN
NTAPI
HalTranslateBusAddress(
    INTERFACE_TYPE InterfaceType,
    ULONG BusNumber,
    PHYSICAL_ADDRESS BusAddress,
    PULONG AddressSpace,
    PPHYSICAL_ADDRESS TranslatedAddress)
{
    ULONG64 Address = BusAddress.QuadPart;

    if (InterfaceType == Internal && !BusNumber && !*AddressSpace)
    {
        *TranslatedAddress = BusAddress;
        return TRUE;
    }
    if (InterfaceType != PCIBus || *AddressSpace > 1)
        return FALSE;

    if (!HalpPciTranslate(BusNumber, *AddressSpace, &Address))
        return FALSE;
    *AddressSpace = 0;
    TranslatedAddress->QuadPart = Address;
    return TRUE;
}

BOOLEAN
HalpInitializePci(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PHALP_PCI_HOST Host;
    PHALP_PCI_BUS Bus;
    ULONG Index;

    if (!HalpPciReadFirmware(LoaderBlock))
        return FALSE;

    for (Host = HalpPciHosts; Host; Host = Host->Next)
    {
        for (Index = 0; Index <= Host->Last - Host->First; Index++)
        {
            Bus = &Host->Bus[Index];
            if (HalpPciIsRoot(Bus) && !(Bus->Firmware ? HalpPciScanFirmware(Bus) : HalpPciConfigure(Bus)))
                return FALSE;
        }
    }
    return TRUE;
}
