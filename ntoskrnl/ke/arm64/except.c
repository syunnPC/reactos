/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 exception dispatch, system services and APC delivery
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

DECLSPEC_NORETURN VOID
KiArm64RestoreTrap(PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception);
ULONG_PTR
KiArm64InvokeService(ULONG_PTR Routine, PULONG_PTR Arguments, ULONG StackBytes);

static
ULONG_PTR
KiSystemService(
    _In_ PKTRAP_FRAME Trap)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKSERVICE_TABLE_DESCRIPTOR Table = Thread->ServiceTable;
    ULONG Service = Trap->Esr & 0xFFFF;
    ULONG Index = Service >> TABLE_OFFSET_BITS;
    ULONG StackBytes = 0;
    ULONG_PTR Arguments[MAXUCHAR / sizeof(ULONG_PTR)];
    PVOID Stack = (PVOID)Trap->Sp;

    KeGetCurrentPrcb()->KeSystemCalls++;
    if (Index >= NUMBER_SERVICE_TABLES)
        return STATUS_INVALID_SYSTEM_SERVICE;
    if (Index == WIN32K_SERVICE_INDEX && !PsGetWin32Session())
        return STATUS_ACCESS_DENIED;
    Table += Index;
    Service &= SERVICE_NUMBER_MASK;
    if (Service >= Table->Limit || !Table->Base[Service])
        return STATUS_INVALID_SYSTEM_SERVICE;

    if (Index == WIN32K_SERVICE_INDEX && KiUserTrap(Trap))
        KiArm64FlushUserBatch();

    RtlCopyMemory(Arguments, Trap->X, 8 * sizeof(ULONG_PTR));
    if (Table->Number[Service] > 8 * sizeof(ULONG_PTR))
    {
        StackBytes = Table->Number[Service] - 8 * sizeof(ULONG_PTR);
        _SEH2_TRY
        {
            if (KiUserTrap(Trap))
                ProbeForRead(Stack, StackBytes, sizeof(ULONG_PTR));
            RtlCopyMemory(&Arguments[8], Stack, StackBytes);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }
    return KiArm64InvokeService(Table->Base[Service], Arguments, StackBytes);
}

static
BOOLEAN
KiDispatchExceptionToUser(
    _Inout_ PKTRAP_FRAME Trap,
    _In_ PCONTEXT Context,
    _In_ PEXCEPTION_RECORD Record)
{
    typedef struct _KUSER_EXCEPTION_STACK
    {
        CONTEXT Context;
        EXCEPTION_RECORD Record;
    } KUSER_EXCEPTION_STACK, *PKUSER_EXCEPTION_STACK;

    PKUSER_EXCEPTION_STACK Frame;
    SIZE_T RecordSize;

    if (Record->NumberParameters > EXCEPTION_MAXIMUM_PARAMETERS)
        return FALSE;
    RecordSize = FIELD_OFFSET(EXCEPTION_RECORD, ExceptionInformation) + Record->NumberParameters * sizeof(ULONG_PTR);
    Frame = ALIGN_DOWN_POINTER_BY(Context->Sp - sizeof(*Frame), 16);
    _SEH2_TRY
    {
        ProbeForWrite(Frame, sizeof(*Frame), 16);
        Frame->Context = *Context;
        RtlZeroMemory(&Frame->Record, sizeof(Frame->Record));
        RtlCopyMemory(&Frame->Record, Record, RecordSize);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;

    Trap->Sp = (ULONG_PTR)Frame;
    Trap->X0 = (ULONG_PTR)&Frame->Record;
    Trap->X1 = (ULONG_PTR)&Frame->Context;
    Trap->X18 = (ULONG_PTR)KeGetCurrentThread()->Teb;
    Trap->Pc = (ULONG_PTR)KeUserExceptionDispatcher;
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
    CONTEXT Context;

    KeGetCurrentPrcb()->KeExceptionDispatchCount++;
    RtlZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_FULL | CONTEXT_X18;
    KeTrapFrameToContext(Trap, Exception, &Context);

    if (FirstChance)
    {
        if ((Mode == KernelMode || KdIsThisAKdTrap(Record, &Context, Mode) ||
             (!PsGetCurrentProcess()->DebugPort && !KdIgnoreUmExceptions)) &&
            KiDebugRoutine(Trap, Exception, Record, &Context, Mode, FALSE))
        {
            goto Handled;
        }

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

    /* Only a debugger can return a handled EL0 exception here. Keep its
     * software step request out of the mask used for user-supplied contexts. */
    if (Mode == UserMode)
        Trap->Spsr |= Context.Cpsr & ARM64_PSR_SS;
}

static
VOID
KiSynchronousException(
    _Inout_ PKTRAP_FRAME Trap,
    _Inout_ PKEXCEPTION_FRAME Exception)
{
    EXCEPTION_RECORD Record = {0};
    ULONG Class = Trap->Esr >> ESR_EC_SHIFT;
    ULONG Fault = Trap->Esr & ESR_ISS_FSC_MASK;
    ULONG Flags;
    NTSTATUS Status;
    KPROCESSOR_MODE Mode = KiGetPreviousMode(Trap);

    Record.ExceptionAddress = (PVOID)Trap->Pc;
    switch (Class)
    {
        case ESR_EC_SVC64:
            if (Mode == UserMode && !(Trap->Esr & 0xFFFF) && PsGetCurrentThread()->ElfDispatcher &&
                PspDispatchElfCall(Trap))
                return;
            Trap->X0 = KiSystemService(Trap);
            return;

        case ESR_EC_IABT_LOWER:
        case ESR_EC_IABT_CURRENT:
        case ESR_EC_DABT_LOWER:
        case ESR_EC_DABT_CURRENT:
            if (Fault == 0x21)
            {
                Record.ExceptionCode = STATUS_DATATYPE_MISALIGNMENT;
                break;
            }
            Flags = (Fault >= 8 && Fault <= 15) ? 1 : 0;
            if (Class == ESR_EC_IABT_LOWER || Class == ESR_EC_IABT_CURRENT)
                Flags |= 16;
            else if (Trap->Esr & ESR_ISS_WNR)
                Flags |= 2;

            if (Fault >= 4 && Fault <= 15)
            {
                Status = MmAccessFault(Flags, (PVOID)Trap->FaultAddress, Mode, Trap);
                if (NT_SUCCESS(Status))
                    return;
            }
            else
            {
                Status = STATUS_ACCESS_VIOLATION;
            }

            Record.ExceptionCode = Status;
            Record.NumberParameters = 2;
            Record.ExceptionInformation[0] = Flags >> 1;
            Record.ExceptionInformation[1] = Trap->FaultAddress;
            break;

        case ESR_EC_BRK64:
            if ((Trap->Esr & 0xFFFF) == 0xF001)
            {
                Record.ExceptionCode = STATUS_ASSERTION_FAILURE;
                break;
            }
            Record.ExceptionCode = STATUS_BREAKPOINT;
            if ((Trap->Esr & 0xFFFF) == 0xF002)
            {
                Record.NumberParameters = 3;
                Record.ExceptionInformation[0] = Trap->X0;
                Record.ExceptionInformation[1] = Trap->X1;
                Record.ExceptionInformation[2] = Trap->X2;
            }
            else
            {
                Record.NumberParameters = 1;
                Record.ExceptionInformation[0] = BREAKPOINT_BREAK;
            }
            break;

        case ESR_EC_STEP_LOWER:
        case ESR_EC_STEP_CURRENT:
        case ESR_EC_WATCHPOINT_LOWER:
        case ESR_EC_WATCHPOINT_CURRENT:
        case ESR_EC_BREAKPOINT_LOWER:
        case ESR_EC_BREAKPOINT_CURRENT:
            Record.ExceptionCode = STATUS_SINGLE_STEP;
            break;

        case ESR_EC_SP_ALIGN:
        case ESR_EC_PC_ALIGN:
            Record.ExceptionCode = STATUS_DATATYPE_MISALIGNMENT;
            break;

        case ESR_EC_FP_EXCEPTION:
            Record.ExceptionCode = STATUS_FLOAT_INVALID_OPERATION;
            if (Trap->Esr & 2)
                Record.ExceptionCode = STATUS_FLOAT_DIVIDE_BY_ZERO;
            else if (Trap->Esr & 4)
                Record.ExceptionCode = STATUS_FLOAT_OVERFLOW;
            else if (Trap->Esr & 8)
                Record.ExceptionCode = STATUS_FLOAT_UNDERFLOW;
            else if (Trap->Esr & 16)
                Record.ExceptionCode = STATUS_FLOAT_INEXACT_RESULT;
            break;

        default:
            Record.ExceptionCode = STATUS_ILLEGAL_INSTRUCTION;
            break;
    }

    KiDispatchException(&Record, Exception, Trap, Mode, TRUE);
}

static
VOID
KiArm64DeliverUserApc(
    _Inout_ PKTRAP_FRAME Trap,
    _Inout_ PKEXCEPTION_FRAME Exception)
{
    PKTHREAD Thread = KeGetCurrentThread();

    while (Thread->ApcState.UserApcPending)
    {
        KfRaiseIrql(APC_LEVEL);
        _enable();
        KiDeliverApc(UserMode, Exception, Trap);
        KeLowerIrql(PASSIVE_LEVEL);
        _disable();
    }
}

DECLSPEC_NORETURN
VOID
KiExceptionExit(
    _In_ PKTRAP_FRAME Trap,
    _In_ PKEXCEPTION_FRAME Exception)
{
    _disable();
    if (KiUserTrap(Trap))
    {
        KiArm64DeliverUserApc(Trap, Exception);
        KeGetCurrentThread()->TrapFrame = (PKTRAP_FRAME)Trap->TrapFrame;
    }
    KiArm64RestoreTrap(Trap, Exception);
}

DECLSPEC_NORETURN
VOID
KiArm64ResumeGuiService(
    _In_ NTSTATUS Status)
{
    PKTRAP_FRAME Trap = KeGetCurrentThread()->TrapFrame;

    if (NT_SUCCESS(Status))
    {
        Trap->X0 = KiSystemService(Trap);
    }
    else
    {
        KeGetCurrentPrcb()->KeSystemCalls++;
        Trap->X0 = Status;
    }
    KiExceptionExit(Trap, (PKEXCEPTION_FRAME)Trap - 1);
}

BOOLEAN
KiArm64TrapDispatch(
    _In_ ULONG Type,
    _Inout_ PKTRAP_FRAME Trap,
    _Inout_ PKEXCEPTION_FRAME Exception)
{
    PKTHREAD Thread = KeGetCurrentThread();
    KPROCESSOR_MODE Mode = KiGetPreviousMode(Trap);
    KPROCESSOR_MODE PreviousMode = Thread->PreviousMode;
    BOOLEAN Service = Type == KI_TRAP_SYNCHRONOUS && (Trap->Esr >> ESR_EC_SHIFT) == ESR_EC_SVC64;

    Trap->PreviousIrql = KeGetCurrentIrql();
    Trap->PreviousMode = Mode;
    Trap->ContextFromKFramesUnwound = FALSE;
    Trap->DebugRegistersValid = FALSE;
    Trap->ExceptionActive = !Service;
    Trap->TrapFrame = (ULONG_PTR)Thread->TrapFrame;
    if (Mode == UserMode || Service)
    {
        Thread->TrapFrame = Trap;
        Thread->PreviousMode = Mode;
    }

    if (Type == KI_TRAP_SYNCHRONOUS)
    {
        if (KeGetTrapFrameInterruptState(Trap))
            _enable();
        if (Service && Mode == UserMode && ((Trap->Esr & 0xFFFF) >> TABLE_OFFSET_BITS) == WIN32K_SERVICE_INDEX &&
            Thread->ServiceTable == KeServiceDescriptorTable && PsGetWin32Session())
        {
            /* Conversion may replace the stack containing both frames. */
            return TRUE;
        }

        KiSynchronousException(Trap, Exception);
        _disable();
    }
    else if (Type == KI_TRAP_SERROR)
    {
        KeBugCheckWithTf(UNEXPECTED_KERNEL_MODE_TRAP, Trap->Esr, Trap->Pc, Trap->FaultAddress, (ULONG_PTR)Trap, Trap);
    }
    else
    {
        HalArm64DispatchInterrupt(Trap, Type == KI_TRAP_FIQ);
    }

    if (Mode == UserMode)
        KiArm64DeliverUserApc(Trap, Exception);
    if (Mode == UserMode || Service)
    {
        Thread->TrapFrame = (PKTRAP_FRAME)Trap->TrapFrame;
        Thread->PreviousMode = PreviousMode;
    }
    return FALSE;
}
