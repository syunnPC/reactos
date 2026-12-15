/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     PE runtime function ranges
 */

#pragma once

static __inline
ULONG64
RtlpFunctionEnd(
    _In_ ULONG64 ImageBase,
    _In_ PRUNTIME_FUNCTION Function)
{
#ifdef _M_ARM64
    ULONG Length;

    if (Function->Flag == 0)
        Length = *(PULONG)(ImageBase + Function->UnwindData) & 0x3ffff;
    else if (Function->Flag == 3)
        Length = 1;
    else
        Length = Function->FunctionLength;

    return (ULONG64)Function->BeginAddress + 4 * Length;
#else
    return Function->EndAddress;
#endif
}
