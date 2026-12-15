/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 hardware description
 */

#include <ntoskrnl.h>

#define PROCESSOR_KEY L"\\Registry\\Machine\\Hardware\\Description\\System\\CentralProcessor"

CODE_SEG("INIT")
NTSTATUS
NTAPI
CmpInitializeMachineDependentConfiguration(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    WCHAR Key[RTL_NUMBER_OF(PROCESSOR_KEY) + 12];
    WCHAR Identifier[96];
    WCHAR Vendor[RTL_NUMBER_OF(L"MIDR_FF")];
    PKPRCB Prcb;
    ULONG Number, Midr;
    NTSTATUS Status;

    Status = RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, L"\\Registry\\Machine\\Hardware\\Description\\System");
    if (!NT_SUCCESS(Status))
        return Status;
    Status = RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, PROCESSOR_KEY);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Number = 0; Number < KeNumberProcessors; Number++)
    {
        Prcb = KiProcessorBlock[Number];
        Midr = (ULONG)Prcb->ProcessorState.ArchState.Midr_El1;
        _snwprintf(Key, RTL_NUMBER_OF(Key), PROCESSOR_KEY L"\\%lu", Number);
        Status = RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, Key);
        if (!NT_SUCCESS(Status))
            return Status;

        /* ACPI derives progressively less specific hardware IDs from these fields. */
        _snwprintf(
            Identifier, RTL_NUMBER_OF(Identifier), L"ARM64 Family %u Model %lu Stepping %u", Prcb->CpuType,
            (Midr >> 4) & 0xFFF, Prcb->CpuStep);
        Status = RtlWriteRegistryValue(
            RTL_REGISTRY_ABSOLUTE, Key, L"Identifier", REG_SZ, Identifier, (wcslen(Identifier) + 1) * sizeof(WCHAR));
        if (!NT_SUCCESS(Status))
            return Status;

        _snwprintf(Vendor, RTL_NUMBER_OF(Vendor), L"MIDR_%02X", Prcb->CpuVendor);
        Status = RtlWriteRegistryValue(
            RTL_REGISTRY_ABSOLUTE, Key, L"VendorIdentifier", REG_SZ, Vendor, (wcslen(Vendor) + 1) * sizeof(WCHAR));
        if (!NT_SUCCESS(Status))
            return Status;

        Status = RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key, L"MIDR", REG_DWORD, &Midr, sizeof(Midr));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}
