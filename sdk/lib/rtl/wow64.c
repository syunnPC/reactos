/*
 * PROJECT:     ReactOS runtime library (RTL)
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Implementation of RtlWow64GetProcessMachines
 * COPYRIGHT:   Copyright 2026 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <rtl.h>

#define NDEBUG
#include <debug.h>

NTSTATUS
NTAPI
RtlWow64GetProcessMachines(
    _In_ HANDLE ProcessHandle,
    _Out_ PUSHORT ProcessMachine,
    _Out_opt_ PUSHORT NativeMachine)
{
    NTSTATUS Status;
    ULONG_PTR Wow64Info;
    USHORT Native = SharedUserData->ImageNumberLow;

    if (Native == IMAGE_FILE_MACHINE_AMD64 ||
        Native == IMAGE_FILE_MACHINE_ARM64 ||
        Native == IMAGE_FILE_MACHINE_IA64)
    {
        /* A native emulator can query its own 32-bit guest via the pseudo handle. */
        Status = NtQueryInformationProcess(ProcessHandle ? ProcessHandle : NtCurrentProcess(),
                                           ProcessWow64Information,
                                           &Wow64Info,
                                           sizeof(Wow64Info),
                                           NULL);
        if (!NT_SUCCESS(Status))
            return Status;

        *ProcessMachine = Wow64Info ? IMAGE_FILE_MACHINE_I386 : Native;
    }
    else
    {
        *ProcessMachine = Native;
    }

    if (NativeMachine)
        *NativeMachine = Native;

    return STATUS_SUCCESS;
}
