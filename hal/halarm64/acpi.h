/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Early ACPI table access
 */

#pragma once

#include <drivers/acpi/acpi.h>

ULONG64
HalpAcpiRoot(
    PLOADER_PARAMETER_BLOCK LoaderBlock);

PDESCRIPTION_HEADER
HalpMapTable(
    ULONG64 Address,
    BOOLEAN Root);
