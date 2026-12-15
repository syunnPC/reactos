/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 user APCs and nested user callbacks
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

DECLSPEC_NORETURN VOID
KiArm64CallbackReturn(PKCALLOUT_FRAME Frame, NTSTATUS Status);

BOOLEAN
KiArm64PushUserContext(
    _In_ PKEXCEPTION_FRAME Exception,
    _Inout_ PKTRAP_FRAME Trap)
{
    CONTEXT Context = {0};
    PCONTEXT UserContext;
    EXCEPTION_RECORD Record;

    UserContext = ALIGN_DOWN_POINTER_BY(Trap->Sp - sizeof(Context), 16);
    Context.ContextFlags = CONTEXT_FULL | CONTEXT_X18;
    KeTrapFrameToContext(Trap, Exception, &Context);
    _SEH2_TRY
    {
        ProbeForWrite(UserContext, sizeof(Context), 16);
        *UserContext = Context;
    }
    _SEH2_EXCEPT((Record = *_SEH2_GetExceptionInformation()->ExceptionRecord), EXCEPTION_EXECUTE_HANDLER)
    {
        Record.ExceptionAddress = (PVOID)Trap->Pc;
        KiDispatchException(&Record, Exception, Trap, UserMode, TRUE);
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;

    Trap->Sp = (ULONG_PTR)UserContext;
    Trap->X18 = (ULONG_PTR)KeGetCurrentThread()->Teb;
    Trap->Spsr = ARM64_PSR_MODE_EL0T;
    return TRUE;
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
    if (!KiArm64PushUserContext(Exception, Trap))
        return;

    Trap->X0 = (ULONG_PTR)NormalContext;
    Trap->X1 = (ULONG_PTR)SystemArgument1;
    Trap->X2 = (ULONG_PTR)SystemArgument2;
    Trap->X3 = (ULONG_PTR)NormalRoutine;
    Trap->X4 = Trap->Sp;
    Trap->Pc = (ULONG_PTR)KeUserApcDispatcher;
}

NTSTATUS
NTAPI
KeRaiseUserException(NTSTATUS Code)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PTEB Teb = Thread->Teb;

    _SEH2_TRY
    {
        Teb->ExceptionCode = Code;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;
    Thread->TrapFrame->Pc = (ULONG_PTR)KeRaiseUserExceptionDispatcher;
    return Code;
}

VOID
KiArm64FlushUserBatch(VOID)
{
    ULONG BatchCount;

    _SEH2_TRY
    {
        BatchCount = NtCurrentTeb()->GdiBatchCount;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return);
    }
    _SEH2_END;

    if (BatchCount)
        KeGdiFlushUserBatch();
}

NTSTATUS
NTAPI
KeUserModeCallback(
    ULONG Index,
    PVOID Argument,
    ULONG Length,
    PVOID *Result,
    PULONG ResultLength)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKTRAP_FRAME Trap = Thread->TrapFrame;
    ULONG64 OldSp = Trap->Sp;
    ULONG64 Registers[3];
    PVOID Buffer = ALIGN_DOWN_POINTER_BY(OldSp - Length, 16);
    NTSTATUS Status;

    ASSERT(KeGetPreviousMode() == UserMode);
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    _SEH2_TRY
    {
        ProbeForWrite(Buffer, Length, 16);
        RtlCopyMemory(Buffer, Argument, Length);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    RtlCopyMemory(Registers, Trap->X, sizeof(Registers));
    Trap->X0 = Index;
    Trap->X1 = Trap->Sp = (ULONG_PTR)Buffer;
    Trap->X2 = Length;
    Status = KiCallUserMode(Result, ResultLength);
    KiArm64FlushUserBatch();
    if (Status != STATUS_CALLBACK_POP_STACK)
    {
        Trap->Sp = OldSp;
        RtlCopyMemory(Trap->X, Registers, sizeof(Registers));
    }
    return Status;
}

NTSTATUS
KiArm64StartCallback(
    _Inout_ PKCALLOUT_FRAME Frame)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKTRAP_FRAME Previous = Thread->TrapFrame;
    PKTRAP_FRAME Trap = (PKTRAP_FRAME)Frame - 1;
    PKEXCEPTION_FRAME Exception = (PKEXCEPTION_FRAME)Trap - 1;
    NTSTATUS Status;

    if ((ULONG_PTR)Frame - KERNEL_STACK_SIZE < Thread->StackLimit)
    {
        Status = MmGrowKernelStack(Frame);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Frame->CallbackStack = (ULONG_PTR)Thread->CallbackStack;
    Frame->InitialStack = (ULONG_PTR)Thread->InitialStack;
    Frame->TrapFrame = (ULONG_PTR)Previous;
    *Trap = *Previous;
    *Exception = *((PKEXCEPTION_FRAME)Previous - 1);
    Exception->TrapFrame = (ULONG_PTR)Trap;
    Trap->VfpState = (ULONG_PTR)Exception->V;
    Trap->Pc = (ULONG_PTR)KeUserCallbackDispatcher;
    Trap->X18 = (ULONG_PTR)Thread->Teb;
    Trap->Spsr = ARM64_PSR_MODE_EL0T;

    _disable();
    Thread->CallbackStack = Frame;
    Thread->InitialStack = Frame;
    KiExceptionExit(Trap, Exception);
}

NTSTATUS
NTAPI
NtCallbackReturn(
    PVOID Result,
    ULONG ResultLength,
    NTSTATUS Status)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKCALLOUT_FRAME Frame = Thread->CallbackStack;
    PKTRAP_FRAME Trap;

    if (!Frame)
        return STATUS_NO_CALLBACK_ACTIVE;
    *(PVOID *)Frame->OutputBuffer = Result;
    *(PULONG)Frame->OutputLength = ResultLength;

    Trap = (PKTRAP_FRAME)Frame->TrapFrame;
    if (Status == STATUS_CALLBACK_POP_STACK)
    {
        ULONG64 Link = Trap->TrapFrame;
        PKEXCEPTION_FRAME Exception = (PKEXCEPTION_FRAME)Trap - 1;
        *Trap = *Thread->TrapFrame;
        *Exception = *((PKEXCEPTION_FRAME)Thread->TrapFrame - 1);
        Trap->TrapFrame = Link;
        Exception->TrapFrame = (ULONG_PTR)Trap;
        Trap->VfpState = (ULONG_PTR)Exception->V;
    }

    _disable();
    Thread->CallbackStack = (PVOID)Frame->CallbackStack;
    Thread->InitialStack = (PVOID)Frame->InitialStack;
    Thread->TrapFrame = Trap;
    KiArm64CallbackReturn(Frame, Status);
}

PVOID
KiArm64MoveStack(
    _In_ PVOID NewBase,
    _In_ PVOID NewLimit,
    _In_ PVOID Stack)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PVOID OldBase = Thread->StackBase;
    LONG_PTR Offset = (PUCHAR)NewBase - (PUCHAR)OldBase;
    PULONG_PTR Frame = Add2Ptr(Stack, Offset);
    PKTRAP_FRAME Trap;

    ASSERT(!Thread->CallbackStack);
    ASSERT((ULONG_PTR)Frame >= (ULONG_PTR)NewLimit);
    RtlCopyMemory(Frame, Stack, (PUCHAR)OldBase - (PUCHAR)Stack);
    while (*Frame > (ULONG_PTR)Stack && *Frame < (ULONG_PTR)OldBase)
    {
        Stack = (PVOID)*Frame;
        *Frame += Offset;
        Frame = (PULONG_PTR)*Frame;
    }
    Thread->StackBase = NewBase;
    Thread->StackLimit = (ULONG_PTR)NewLimit;
    Thread->InitialStack = Add2Ptr(Thread->InitialStack, Offset);
    Thread->LargeStack = TRUE;
    Trap = Thread->TrapFrame;
    if (Trap)
    {
        Thread->TrapFrame = Trap = Add2Ptr(Trap, Offset);
        Trap->VfpState += Offset;
        ((PKEXCEPTION_FRAME)Trap - 1)->TrapFrame = (ULONG_PTR)Trap;
    }
    return OldBase;
}
