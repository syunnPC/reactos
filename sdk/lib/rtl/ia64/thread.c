/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 user thread initialization
 */

#include <rtl.h>
#include "userstack.h"

NTSTATUS
NTAPI
RtlpInitializeUserContext(
    _In_ HANDLE ProcessHandle,
    _Out_ PCONTEXT Context,
    _In_ PINITIAL_TEB InitialTeb,
    _In_ PVOID StartAddress,
    _In_reads_(ArgumentCount) PVOID *Arguments,
    _In_ ULONG ArgumentCount)
{
    PLABEL_DESCRIPTOR Descriptor;
    NTSTATUS Status;

    /* Both the function descriptor and register stack belong to the target. */
    Status = ZwReadVirtualMemory(ProcessHandle, StartAddress, &Descriptor, sizeof(Descriptor), NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    return RtlpSetUserContext(ProcessHandle, Context, InitialTeb, &Descriptor, Arguments, ArgumentCount);
}

VOID
NTAPI
RtlInitializeContext(
    _In_ HANDLE ProcessHandle,
    _Out_ PCONTEXT ThreadContext,
    _In_opt_ PVOID ThreadStartParam,
    _In_ PTHREAD_START_ROUTINE ThreadStartAddress,
    _In_ PVOID StackBase)
{
    MEMORY_BASIC_INFORMATION Memory;
    INITIAL_TEB InitialTeb;
    NTSTATUS Status;

    if ((ULONG_PTR)StackBase & (STACK_ALIGN - 1))
        RtlRaiseStatus(STATUS_BAD_INITIAL_STACK);

    Status = ZwQueryVirtualMemory(
        ProcessHandle, (PUCHAR)StackBase - 1, MemoryBasicInformation, &Memory, sizeof(Memory), NULL);
    if (!NT_SUCCESS(Status))
        RtlRaiseStatus(Status);

    InitialTeb.StackBase = StackBase;
    InitialTeb.AllocatedStackBase = Memory.AllocationBase;
    Status =
        RtlpInitializeUserContext(ProcessHandle, ThreadContext, &InitialTeb, ThreadStartAddress, &ThreadStartParam, 1);
    if (!NT_SUCCESS(Status))
        RtlRaiseStatus(Status);
}
