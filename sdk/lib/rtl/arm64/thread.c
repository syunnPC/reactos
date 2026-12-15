/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ARM64 user thread initialization
 */

#include <rtl.h>

VOID
NTAPI
RtlInitializeContext(
    _In_ HANDLE ProcessHandle,
    _Out_ PCONTEXT ThreadContext,
    _In_opt_ PVOID ThreadStartParam,
    _In_ PTHREAD_START_ROUTINE ThreadStartAddress,
    _In_ PVOID StackBase)
{
    UNREFERENCED_PARAMETER(ProcessHandle);

    if ((ULONG_PTR)StackBase & 0xF)
        RtlRaiseStatus(STATUS_BAD_INITIAL_STACK);

    /* EL0t uses SP_EL0. The kernel supplies the new thread's TEB in x18. */
    RtlZeroMemory(ThreadContext, sizeof(*ThreadContext));
    ThreadContext->X0 = (ULONG_PTR)ThreadStartParam;
    ThreadContext->Sp = (ULONG_PTR)StackBase;
    ThreadContext->Pc = (ULONG_PTR)ThreadStartAddress;
    ThreadContext->ContextFlags = CONTEXT_FULL;
}
