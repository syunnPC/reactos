/*
 * PROJECT:     ReactOS PCI and ACPI bus drivers
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI INTx routing through an ACPI host bridge
 */

#pragma once

static const GUID GUID_ACPI_PCI_ROUTING_INTERFACE =
    {0xd73f8942, 0x51c1, 0x48a0, {0x95, 0x42, 0x17, 0x18, 0x8f, 0xec, 0x9c, 0x92}};

typedef struct _ACPI_PCI_ROUTING_INTERFACE
{
    INTERFACE Interface;
    NTSTATUS (NTAPI *GetInterrupt)(
        _In_ PVOID Context,
        _In_reads_(Count) PCI_SLOT_NUMBER *Path,
        _In_ ULONG Count,
        _In_ UCHAR Pin,
        _In_ UCHAR Line,
        _Out_ PULONG Interrupt);
} ACPI_PCI_ROUTING_INTERFACE, *PACPI_PCI_ROUTING_INTERFACE;
