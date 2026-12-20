/*
 * PROJECT:     ReactOS C runtime library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 exception handlers
 */

#include <stdarg.h>
#include <fpieee.h>
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winternl.h>
#include "msvcrt.h"
#include "wine/debug.h"
#include "cppexcept.h"

typedef void *(__cdecl *CXX_HANDLER)(ULONG_PTR, ULONG_PTR);

void *
call_catch_handler(EXCEPTION_RECORD *rec)
{
    PLABEL_DESCRIPTOR handler = {rec->ExceptionInformation[5], rec->ExceptionInformation[9]};
    return ((CXX_HANDLER)&handler)(rec->ExceptionInformation[1], rec->ExceptionInformation[8]);
}

void *
call_unwind_handler(void *func, ULONG_PTR frame, DISPATCHER_CONTEXT *dispatch)
{
    PLABEL_DESCRIPTOR handler = {(ULONG_PTR)func, dispatch->ContextRecord->IntGp};
    return ((CXX_HANDLER)&handler)(frame, dispatch->EstablisherFrame.BackingStoreFp);
}

ULONG_PTR
get_exception_pc(DISPATCHER_CONTEXT *dispatch)
{
    return dispatch->ControlPc;
}

void __cdecl
_local_unwind(void *frame, void *target)
{
    RtlUnwind(frame, target, NULL, NULL);
}

static void
get_fp_flags(_FPIEEE_EXCEPTION_FLAGS *flags, ULONG64 bits)
{
    flags->InvalidOperation = bits & 1;
    flags->ZeroDivide = (bits >> 2) & 1;
    flags->Overflow = (bits >> 3) & 1;
    flags->Underflow = (bits >> 4) & 1;
    flags->Inexact = (bits >> 5) & 1;
}

int
handle_fpieee_flt(__msvcrt_ulong code, EXCEPTION_POINTERS *ep, int(__cdecl *handler)(_FPIEEE_RECORD *))
{
    _FPIEEE_RECORD rec = {0};
    ULONG64 fpsr = ep->ContextRecord->StFPSR;

    /* Software exceptions supply the complete operation record. */
    if (ep->ExceptionRecord->NumberParameters == 1 && ep->ExceptionRecord->ExceptionInformation[0])
        return handler((_FPIEEE_RECORD *)ep->ExceptionRecord->ExceptionInformation[0]);

    rec.RoundingMode = (fpsr >> 10) & 3;
    switch ((fpsr >> 8) & 3)
    {
        case 0:
            rec.Precision = _FpPrecision24;
            break;
        case 2:
            rec.Precision = _FpPrecision53;
            break;
        default:
            rec.Precision = _FpPrecisionFull;
            break;
    }
    get_fp_flags(&rec.Status, fpsr >> 13);
    get_fp_flags(&rec.Enable, ~fpsr);
    rec.Cause.InvalidOperation = code == STATUS_FLOAT_INVALID_OPERATION;
    rec.Cause.ZeroDivide = code == STATUS_FLOAT_DIVIDE_BY_ZERO;
    rec.Cause.Overflow = code == STATUS_FLOAT_OVERFLOW;
    rec.Cause.Underflow = code == STATUS_FLOAT_UNDERFLOW;
    rec.Cause.Inexact = code == STATUS_FLOAT_INEXACT_RESULT;
    return handler(&rec);
}
