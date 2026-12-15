/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS NT Library
 * FILE:            dll/ntdll/dispatch/dispatch.c
 * PURPOSE:         User-Mode NT Dispatchers
 * PROGRAMERS:      Alex Ionescu (alex@relsoft.net)
 *                  David Welch <welch@cwcom.net>
 */

/* INCLUDES *****************************************************************/

#include <ntdll.h>

#define NDEBUG
#include <debug.h>

typedef NTSTATUS (NTAPI *USER_CALL)(PVOID Argument, ULONG ArgumentLength);

/* FUNCTIONS ****************************************************************/

#ifdef _M_IA64
VOID
NTAPI
KiUserApcDispatch(
    PVOID NormalContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2,
    VOID(NTAPI *NormalRoutine)(PVOID, PVOID, PVOID, PCONTEXT),
    PCONTEXT Context)
{
    NormalRoutine(NormalContext, SystemArgument1, SystemArgument2, Context);
    RtlRaiseStatus(NtContinue(Context, TRUE));
}
#endif

/*
 * @implemented
 */
VOID
NTAPI
#if defined(_M_IA64) || (defined(_M_ARM64) && !defined(_MSC_VER))
KiUserExceptionDispatch(PEXCEPTION_RECORD ExceptionRecord, PCONTEXT Context)
#else
KiUserExceptionDispatcher(PEXCEPTION_RECORD ExceptionRecord,
                          PCONTEXT Context)
#endif
{
    EXCEPTION_RECORD NestedExceptionRecord;
    NTSTATUS Status;

    /* Dispatch the exception and check the result */
    if (RtlDispatchException(ExceptionRecord, Context))
    {
        /* Continue executing */
        Status = NtContinue(Context, FALSE);
    }
    else
    {
        /* Raise an exception */
        Status = NtRaiseException(ExceptionRecord, Context, FALSE);
    }

    /* Setup the Exception record */
    NestedExceptionRecord.ExceptionCode = Status;
    NestedExceptionRecord.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    NestedExceptionRecord.ExceptionRecord = ExceptionRecord;
    NestedExceptionRecord.ExceptionAddress = _ReturnAddress();
    NestedExceptionRecord.NumberParameters = 0;

    /* Raise the exception */
    RtlRaiseException(&NestedExceptionRecord);
}

/*
 * @implemented
 */
VOID
NTAPI
KiRaiseUserExceptionDispatcher(VOID)
{
    EXCEPTION_RECORD ExceptionRecord;

    /* Setup the exception record */
    ExceptionRecord.ExceptionCode = ((PTEB)NtCurrentTeb())->ExceptionCode;
    ExceptionRecord.ExceptionFlags = 0;
    ExceptionRecord.ExceptionRecord = NULL;
    ExceptionRecord.NumberParameters = 0;

    /* Raise the exception */
    RtlRaiseException(&ExceptionRecord);
}

/*
 * @implemented
 */
VOID
NTAPI
#ifdef _M_IA64
KiUserCallbackDispatch(ULONG Index, PVOID Argument, ULONG ArgumentLength)
#else
KiUserCallbackDispatcher(ULONG Index,
                         PVOID Argument,
                         ULONG ArgumentLength)
#endif
{
    /* Return with the result of the callback function */
    USER_CALL *KernelCallbackTable = NtCurrentPeb()->KernelCallbackTable;
    NTSTATUS Status = KernelCallbackTable[Index](Argument, ArgumentLength);
    Status = ZwCallbackReturn(NULL, 0, Status);
    RtlRaiseStatus(Status);
}
