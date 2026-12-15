/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 exception and user APC delivery
 */

#include <ntoskrnl.h>

#define KI_CONTEXT_FLAGS (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT)

static
BOOLEAN
KiDispatchExceptionToUser(
    _Inout_ PKTRAP_FRAME Trap,
    _In_ PCONTEXT Context,
    _In_ PEXCEPTION_RECORD Record)
{
    struct
    {
        CONTEXT Context;
        EXCEPTION_RECORD Record;
    } *Frame;
    SIZE_T Size;

    if (Record->NumberParameters > EXCEPTION_MAXIMUM_PARAMETERS)
        return FALSE;
    Size = FIELD_OFFSET(EXCEPTION_RECORD, ExceptionInformation) + Record->NumberParameters * sizeof(ULONG_PTR);
    Frame = ALIGN_DOWN_POINTER_BY(Trap->IntSp - sizeof(*Frame), STACK_ALIGN);
    _SEH2_TRY
    {
        ProbeForWrite(Frame, sizeof(*Frame), STACK_ALIGN);
        Frame->Context = *Context;
        RtlZeroMemory(&Frame->Record, sizeof(Frame->Record));
        RtlCopyMemory(&Frame->Record, Record, Size);
        KiIa64SetUserDispatcher(Trap, KeUserExceptionDispatcher, Frame);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;
    Trap->IntT5 = (ULONG_PTR)&Frame->Record;
    Trap->IntT6 = (ULONG_PTR)&Frame->Context;
    return TRUE;
}

VOID
NTAPI
KiDispatchException(
    _Inout_ PEXCEPTION_RECORD Record,
    _Inout_ PKEXCEPTION_FRAME Exception,
    _Inout_ PKTRAP_FRAME Trap,
    _In_ KPROCESSOR_MODE Mode,
    _In_ BOOLEAN FirstChance)
{
    CONTEXT Context = {0};

    KeGetCurrentPrcb()->KeExceptionDispatchCount++;
    Context.ContextFlags = KI_CONTEXT_FLAGS | CONTEXT_EXCEPTION_ACTIVE;
    KeTrapFrameToContext(Trap, Exception, &Context);

    if (FirstChance)
    {
        if ((Mode == KernelMode || KdIsThisAKdTrap(Record, &Context, Mode) ||
             (!PsGetCurrentProcess()->DebugPort && !KdIgnoreUmExceptions)) &&
            KiDebugRoutine(Trap, Exception, Record, &Context, Mode, FALSE))
            goto Handled;

        if (Mode == KernelMode)
        {
            if (RtlDispatchException(Record, &Context))
                goto Handled;
        }
        else if (DbgkForwardException(Record, TRUE, FALSE) || KiDispatchExceptionToUser(Trap, &Context, Record))
        {
            return;
        }
    }

    if (Mode == UserMode)
    {
        if (DbgkForwardException(Record, TRUE, TRUE) || DbgkForwardException(Record, FALSE, TRUE))
            return;
        ZwTerminateProcess(NtCurrentProcess(), Record->ExceptionCode);
    }
    else if (KiDebugRoutine(Trap, Exception, Record, &Context, Mode, TRUE))
    {
        goto Handled;
    }

    KeBugCheckWithTf(
        KMODE_EXCEPTION_NOT_HANDLED, Record->ExceptionCode, (ULONG_PTR)Record->ExceptionAddress, (ULONG_PTR)Trap,
        (ULONG_PTR)Exception, Trap);

Handled:
    KeContextToTrapFrame(&Context, Exception, Trap, Context.ContextFlags, Mode);
}

VOID
KiIa64Exception(
    _In_ ULONG Vector,
    _Inout_ PKTRAP_FRAME Trap,
    _Inout_ PKEXCEPTION_FRAME Exception)
{
    EXCEPTION_RECORD Record = {0};
    KPROCESSOR_MODE Mode = KiGetPreviousMode(Trap);
    ULONG Flags;

    Record.ExceptionAddress = (PVOID)KeGetTrapFramePc(Trap);
    switch (Vector)
    {
        case 0x0400: /* Instruction and data translation faults */
        case 0x0800:
        case 0x0C00:
        case 0x1000:
        case 0x2000: /* Dirty and access bits */
        case 0x2400:
        case 0x2800:
        case 0x5000: /* Page not present */
        case 0x5200: /* Instruction and data access rights */
        case 0x5300:
            Flags = (Vector == 0x5200 || Vector == 0x5300 || Vector == 0x2000 || Vector == 0x2400 || Vector == 0x2800);
            if (Trap->StISR & (1ULL << 32))
                Flags |= 16;
            if (Trap->StISR & (1ULL << 33))
                Flags |= 2;
            Record.ExceptionCode = MmAccessFault(Flags, (PVOID)Trap->StIFA, Mode, Trap);
            if (NT_SUCCESS(Record.ExceptionCode))
            {
                KeInvalidateTlbEntry((PVOID)Trap->StIFA);
                return;
            }
            Record.NumberParameters = 2;
            Record.ExceptionInformation[0] = Flags >> 1;
            Record.ExceptionInformation[1] = Trap->StIFA;
            break;

        case 0x2C00:
            if (Trap->StIIM == 0x10002C)
            {
                Record.ExceptionCode = STATUS_ASSERTION_FAILURE;
                break;
            }
            if (Trap->StIIM == 0x100029)
            {
                if (Mode == KernelMode)
                    KeBugCheckWithTf(
                        KERNEL_SECURITY_CHECK_FAILURE, Trap->IntV0, (ULONG_PTR)Trap, (ULONG_PTR)Exception, 0, Trap);
                Record.ExceptionCode = STATUS_STACK_BUFFER_OVERRUN;
                Record.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
                Record.NumberParameters = 1;
                Record.ExceptionInformation[0] = Trap->IntV0;
                KiDispatchException(&Record, Exception, Trap, Mode, FALSE);
                return;
            }
            Record.ExceptionCode = STATUS_BREAKPOINT;
            Record.NumberParameters = 1;
            Record.ExceptionInformation[0] = BREAKPOINT_BREAK;
            if (Trap->StIIM == 0x100002)
            {
                Record.NumberParameters = 5;
                Record.ExceptionInformation[0] = Trap->IntV0;
                Record.ExceptionInformation[1] = Trap->IntT5;
                Record.ExceptionInformation[2] = Trap->IntT6;
                Record.ExceptionInformation[3] = Trap->IntT7;
                Record.ExceptionInformation[4] = Trap->IntT8;
            }
            break;

        case 0x5900:
        case 0x5F00:
        case 0x6000:
            Record.ExceptionCode = STATUS_SINGLE_STEP;
            break;
        case 0x5A00:
            Record.ExceptionCode = STATUS_DATATYPE_MISALIGNMENT;
            break;
        case 0x5C00:
        case 0x5D00:
            Record.ExceptionCode = STATUS_FLOAT_INVALID_OPERATION;
            break;
        default:
            Record.ExceptionCode = STATUS_ILLEGAL_INSTRUCTION;
            break;
    }

    KiDispatchException(&Record, Exception, Trap, Mode, TRUE);
}

VOID
NTAPI
KiInitializeUserApc(
    PKEXCEPTION_FRAME Exception,
    PKTRAP_FRAME Trap,
    PKNORMAL_ROUTINE NormalRoutine,
    PVOID NormalContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2)
{
    CONTEXT Context = {0};
    PCONTEXT UserContext;
    EXCEPTION_RECORD Record;

    UserContext = ALIGN_DOWN_POINTER_BY(Trap->IntSp - sizeof(Context), STACK_ALIGN);
    Context.ContextFlags = KI_CONTEXT_FLAGS;
    KeTrapFrameToContext(Trap, Exception, &Context);
    _SEH2_TRY
    {
        ProbeForWrite(UserContext, sizeof(Context), STACK_ALIGN);
        *UserContext = Context;
        KiIa64SetUserDispatcher(Trap, KeUserApcDispatcher, UserContext);
    }
    _SEH2_EXCEPT((Record = *_SEH2_GetExceptionInformation()->ExceptionRecord), EXCEPTION_EXECUTE_HANDLER)
    {
        Record.ExceptionAddress = (PVOID)KeGetTrapFramePc(Trap);
        KiDispatchException(&Record, Exception, Trap, UserMode, TRUE);
        _SEH2_YIELD(return);
    }
    _SEH2_END;

    Trap->IntT5 = (ULONG_PTR)NormalContext;
    Trap->IntT6 = (ULONG_PTR)SystemArgument1;
    Trap->IntT7 = (ULONG_PTR)SystemArgument2;
    Trap->IntT8 = (ULONG_PTR)NormalRoutine;
    Trap->IntT9 = (ULONG_PTR)UserContext;
}
