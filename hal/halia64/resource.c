/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     EFI PCI root bridge windows and bus resource translation
 */

#include "hal.h"
#include "pci.h"
#include <drivers/acpi/acpi.h>

BOOLEAN
HalpInitializePci(PIA64_LOADER_BLOCK Loader)
{
    PHALP_PCI_HOST Host;
    PDESCRIPTION_HEADER Table;
    ULONG Index;

    if (HalpPciHosts)
        return TRUE;

    for (Index = 0; Index < Loader->PciRootBridgeCount; ++Index)
    {
        if (!HalpPciEfi(&Loader->PciRootBridges[Index], TRUE))
            return FALSE;
    }

    Table = HalpPhysicalMemory((PVOID)HalpPciDsdt);
    if (Table && Table->Signature == DSDT_SIGNATURE && Table->Length >= sizeof(*Table) &&
        HalpChecksum(Table, Table->Length) && !HalpPciParseDsdt(Table))
        return FALSE;

    for (Host = HalpPciHosts; Host; Host = Host->Next)
    {
        if (!HalpPciScanFirmware(Host->Bus))
            return FALSE;
    }
    return TRUE;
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

    if (*AddressSpace > 1 || (*AddressSpace && !HalpIoBase))
        return FALSE;

    switch (InterfaceType)
    {
        case Internal:
        case Isa:
        case Eisa:
            if (BusNumber || (*AddressSpace && Address > MAXUSHORT))
                return FALSE;
            break;

        case PCIBus:
            if (!HalpPciTranslate(BusNumber, *AddressSpace, &Address))
                return FALSE;
            break;

        default:
            return FALSE;
    }
    TranslatedAddress->QuadPart = Address;
    return TRUE;
}
