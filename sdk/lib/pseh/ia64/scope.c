/*
 * PROJECT:     ReactOS Portable Structured Exception Handling
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 exception and termination handlers
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <ndk/rtlfuncs.h>
#include <pseh/pseh2.h>

VOID
_SEH2Leave(_SEH2_SCOPE *Scope)
{
    __asm__ volatile ("mov b5 = %0;;" :: "r"(Scope->Previous) : "memory");
    if (Scope->Finally)
        Scope->Finally(FALSE, Scope->Data);
}

EXCEPTION_DISPOSITION
__cdecl
_SEH2FrameHandler(
    PEXCEPTION_RECORD Record,
    ULONG64 MemoryStackFp,
    ULONG64 BackingStoreFp,
    PCONTEXT Context,
    PDISPATCHER_CONTEXT Dispatcher,
    ULONG64 GlobalPointer)
{
    EXCEPTION_POINTERS Pointers = {Record, Context};
    PCONTEXT Current = Dispatcher->ContextRecord;
    _SEH2_SCOPE *Scope = (_SEH2_SCOPE *)Current->BrS4;
    LONG Result;

    /* b5 may already name the enclosing function's innermost scope. */
    while ((ULONG_PTR)Scope >= Current->IntSp && (ULONG_PTR)Scope <= MemoryStackFp - sizeof(*Scope))
    {
        Dispatcher->CallerContext->BrS4 = (ULONG_PTR)Scope->Previous;
        if (Record->ExceptionFlags & EXCEPTION_UNWIND)
        {
            if ((Record->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && (ULONG_PTR)Scope->Resume == Dispatcher->TargetIp)
            {
                Current->BrS4 = (ULONG_PTR)Scope->Previous;
                break;
            }

            /* A second unwind from a termination handler resumes outside it. */
            Current->BrS4 = (ULONG_PTR)Scope->Previous;
            if (Scope->Finally)
                Scope->Finally(TRUE, Scope->Data);
        }
        else if (Scope->Filter)
        {
            Scope->Code = Record->ExceptionCode;
            Result = Scope->Filter(&Pointers, Scope->Data);
            if (Result < 0)
                return ExceptionContinueExecution;
            if (Result > 0)
            {
                Scope->Code = Record->ExceptionCode;
                if (Dispatcher->UnwindFromContext)
                    Dispatcher->UnwindFromContext(
                        Dispatcher->EstablisherFrame, Scope->Resume, Record, (PVOID)1, Context,
                        Dispatcher->HistoryTable);
                else
                    RtlUnwindEx(
                        Dispatcher->EstablisherFrame, Scope->Resume, Record, (PVOID)1, Current,
                        Dispatcher->HistoryTable);
            }
        }
        Scope = Scope->Previous;
    }

    return ExceptionContinueSearch;
}
