/*
 * PROJECT:     ReactOS System Libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     User stack management
 */

#pragma once

NTSTATUS
NTAPI
RtlpAllocateUserStack(
    _In_ HANDLE ProcessHandle,
    _In_ SIZE_T StackReserve,
    _In_ SIZE_T StackCommit,
    _In_ ULONG_PTR ZeroBits,
    _Out_ PINITIAL_TEB InitialTeb);

VOID
NTAPI
RtlpFreeUserStack(
    _In_ HANDLE ProcessHandle,
    _Inout_ PINITIAL_TEB InitialTeb);

#ifdef _M_IA64
static inline
NTSTATUS
RtlpSetUserContext(
    _In_ HANDLE ProcessHandle,
    _Out_ PCONTEXT Context,
    _In_ PINITIAL_TEB InitialTeb,
    _In_ const PLABEL_DESCRIPTOR *Descriptor,
    _In_reads_(ArgumentCount) PVOID *Arguments,
    _In_ ULONG ArgumentCount)
{
    NTSTATUS Status;

    Status = ZwWriteVirtualMemory(
        ProcessHandle, InitialTeb->AllocatedStackBase, Arguments, ArgumentCount * sizeof(PVOID), NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory(Context, sizeof(*Context));
    Context->ContextFlags = CONTEXT_FULL;
    Context->StIIP = Descriptor->EntryPoint;
    Context->IntGp = Descriptor->GlobalPointer;
    Context->IntSp = (ULONG_PTR)InitialTeb->StackBase - STACK_SCRATCH_AREA;
    Context->StFPSR = 0x0009804C0270033FULL;
    Context->RsBSP = Context->RsBSPSTORE = (ULONG_PTR)InitialTeb->AllocatedStackBase;
    Context->RsRSC = 0xF; /* Eager mode, PL3 */
    Context->StIFS = (1ULL << 63) | ArgumentCount;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
RtlpInitializeUserContext(
    _In_ HANDLE ProcessHandle,
    _Out_ PCONTEXT Context,
    _In_ PINITIAL_TEB InitialTeb,
    _In_ PVOID StartAddress,
    _In_reads_(ArgumentCount) PVOID *Arguments,
    _In_ ULONG ArgumentCount);
#endif
