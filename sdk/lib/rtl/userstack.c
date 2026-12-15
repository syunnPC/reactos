/*
 * PROJECT:     ReactOS System Libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     User stack management
 */

#include <rtl.h>
#include "userstack.h"

VOID
NTAPI
RtlpFreeUserStack(
    _In_ HANDLE ProcessHandle,
    _Inout_ PINITIAL_TEB InitialTeb)
{
    SIZE_T Size = 0;

    ZwFreeVirtualMemory(ProcessHandle, &InitialTeb->AllocatedStackBase, &Size, MEM_RELEASE);
    RtlZeroMemory(InitialTeb, sizeof(*InitialTeb));
}

NTSTATUS
NTAPI
RtlpAllocateUserStack(
    _In_ HANDLE ProcessHandle,
    _In_ SIZE_T StackReserve,
    _In_ SIZE_T StackCommit,
    _In_ ULONG_PTR ZeroBits,
    _Out_ PINITIAL_TEB InitialTeb)
{
    NTSTATUS Status;
    SIZE_T GuardSize;
    PVOID Base;
    ULONG OldProtect;

    /* A commit at least as large as the reserve grows it in megabyte units. */
    if (StackCommit > MAXULONG_PTR - (1024 * 1024 - 1) || StackReserve > MAXULONG_PTR - (MM_ALLOCATION_GRANULARITY - 1))
    {
        return STATUS_INTEGER_OVERFLOW;
    }
    if (StackCommit >= StackReserve)
        StackReserve = ROUND_UP(StackCommit, 1024 * 1024);

    StackCommit = ROUND_UP(StackCommit, PAGE_SIZE);
    StackReserve = ROUND_UP(StackReserve, MM_ALLOCATION_GRANULARITY);

    GuardSize = StackReserve > StackCommit ? PAGE_SIZE : 0;
#ifdef _M_IA64
    /* The backing store grows up, the memory stack down. Keep a reserved
     * page between them even if both halves are fully committed. */
    if (StackReserve > (MAXULONG_PTR - PAGE_SIZE) / 2)
        return STATUS_INTEGER_OVERFLOW;
    StackReserve = 2 * StackReserve + PAGE_SIZE;
#endif

    RtlZeroMemory(InitialTeb, sizeof(*InitialTeb));
    Status = ZwAllocateVirtualMemory(
        ProcessHandle, &InitialTeb->AllocatedStackBase, ZeroBits, &StackReserve, MEM_RESERVE, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;

    InitialTeb->StackBase = (PUCHAR)InitialTeb->AllocatedStackBase + StackReserve;
    InitialTeb->StackLimit = (PUCHAR)InitialTeb->StackBase - StackCommit;

    /* Leave the guard page below the usable range. */
    StackCommit += GuardSize;
    Base = (PUCHAR)InitialTeb->StackLimit - GuardSize;
    Status = ZwAllocateVirtualMemory(ProcessHandle, &Base, 0, &StackCommit, MEM_COMMIT, PAGE_READWRITE);
    if (NT_SUCCESS(Status) && GuardSize)
    {
        Status = ZwProtectVirtualMemory(ProcessHandle, &Base, &GuardSize, PAGE_GUARD | PAGE_READWRITE, &OldProtect);
    }
#ifdef _M_IA64
    if (NT_SUCCESS(Status))
    {
        Base = InitialTeb->AllocatedStackBase;
        Status = ZwAllocateVirtualMemory(ProcessHandle, &Base, 0, &StackCommit, MEM_COMMIT, PAGE_READWRITE);
        if (NT_SUCCESS(Status) && GuardSize)
        {
            Base = (PUCHAR)Base + StackCommit - GuardSize;
            Status = ZwProtectVirtualMemory(ProcessHandle, &Base, &GuardSize, PAGE_GUARD | PAGE_READWRITE, &OldProtect);
        }
    }
#endif
    if (!NT_SUCCESS(Status))
        RtlpFreeUserStack(ProcessHandle, InitialTeb);

    return Status;
}
