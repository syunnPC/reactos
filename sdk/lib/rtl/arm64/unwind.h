/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Internal ARM64 unwind interfaces
 */

#pragma once

ULONG64
RtlpStripPac(
    ULONG64 Address);

BOOLEAN
NTAPI
RtlpGetUserStackLimits(
    _Inout_ PCONTEXT Context,
    _Out_ PULONG_PTR LowLimit,
    _Out_ PULONG_PTR HighLimit);

BOOLEAN
RtlpVirtualUnwind(
    ULONG64 ImageBase,
    ULONG64 ControlPc,
    PRUNTIME_FUNCTION Function,
    PCONTEXT Context,
    PVOID *HandlerData,
    PEXCEPTION_ROUTINE *Handler,
    PKNONVOLATILE_CONTEXT_POINTERS Pointers,
    ULONG64 LowLimit,
    ULONG64 HighLimit);
