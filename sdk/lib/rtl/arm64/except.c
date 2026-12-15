/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ARM64 exception dispatch and stack unwinding
 */

#include <rtl.h>
#include <setjmp.h>
#include "unwind.h"

DECLSPEC_NORETURN VOID
RtlpRestoreContext(PCONTEXT Context);
ULONG64
RtlpCallConsolidate(PEXCEPTION_RECORD Record, PCONTEXT Context, ULONG_PTR Callback);
LONG
RtlpCallFilter(PVOID Argument, PBYTE Registers, ULONG_PTR Handler);

EXCEPTION_DISPOSITION
RtlpExecuteHandler(
    PEXCEPTION_RECORD Record,
    PVOID Frame,
    PCONTEXT Context,
    PDISPATCHER_CONTEXT Dispatcher);

VOID
NTAPI
RtlRestoreContext(
    _In_ PCONTEXT Context,
    _In_opt_ PEXCEPTION_RECORD Record)
{
    _JUMP_BUFFER *Buffer;
    ULONG i;

    if (Record && Record->NumberParameters)
    {
        if (Record->ExceptionCode == STATUS_LONGJUMP)
        {
            Buffer = (_JUMP_BUFFER *)Record->ExceptionInformation[0];
            RtlCopyMemory(&Context->X19, &Buffer->X19, 12 * sizeof(ULONG64));
            Context->Pc = Buffer->Lr;
            Context->Sp = Buffer->Sp;
            Context->Fpcr = Buffer->Fpcr;
            Context->Fpsr = Buffer->Fpsr;
            for (i = 0; i < 8; i++)
                Context->V[8 + i].D[0] = Buffer->D[i];
        }
        else if (Record->ExceptionCode == STATUS_UNWIND_CONSOLIDATE)
        {
            Context->Pc = RtlpCallConsolidate(Record, Context, Record->ExceptionInformation[0]);
        }
    }

    RtlpRestoreContext(Context);
}

DECLSPEC_NORETURN
VOID
RtlpRaiseException(PEXCEPTION_RECORD Record, PCONTEXT Context)
{
    NTSTATUS Status;

    Context->ContextFlags |= CONTEXT_ARM64_UNWOUND_TO_CALL;
    if (RtlpCheckForActiveDebugger())
        Status = ZwRaiseException(Record, Context, TRUE);
    else if (RtlDispatchException(Record, Context))
    {
        if (RtlpGetMode() == KernelMode)
            RtlRestoreContext(Context, NULL);
        Status = ZwContinue(Context, FALSE);
    }
    else
        Status = ZwRaiseException(Record, Context, FALSE);

    RtlRaiseStatus(Status);
}

EXCEPTION_DISPOSITION
RtlpHandlerException(
    PEXCEPTION_RECORD Record,
    PVOID Frame,
    PCONTEXT Context,
    PDISPATCHER_CONTEXT Dispatcher)
{
    /* The last two slots of RtlpExecuteHandler hold the interrupted dispatch. */
    PULONG_PTR Slots = (PULONG_PTR)Frame - 2;
    PDISPATCHER_CONTEXT Previous = (PDISPATCHER_CONTEXT)Slots[0];

    if (!(Record->ExceptionFlags & EXCEPTION_UNWIND))
    {
        if (!(Slots[1] & EXCEPTION_UNWIND))
        {
            Dispatcher->EstablisherFrame = Previous->EstablisherFrame;
            return ExceptionNestedException;
        }
    }
    else if (Slots[1] & EXCEPTION_UNWIND)
    {
        /* Resume after the termination handler that initiated this unwind. */
        ULONG_PTR TargetPc = Dispatcher->TargetPc;
        *Dispatcher = *Previous;
        Dispatcher->TargetPc = TargetPc;
        return ExceptionCollidedUnwind;
    }

    return ExceptionContinueSearch;
}

static
VOID
RtlpSaveNonVolatileRegisters(
    PDISPATCHER_CONTEXT Dispatcher,
    DISPATCHER_CONTEXT_NONVOLREG_ARM64 *Registers,
    PCONTEXT Context)
{
    ULONG i;

    RtlCopyMemory(Registers->GpNvRegs, &Context->X19, NONVOL_INT_SIZE_ARM64);
    for (i = 0; i < NONVOL_FP_NUMREG_ARM64; i++)
        Registers->FpNvRegs[i] = Context->V[8 + i].D[0];
    Dispatcher->NonVolatileRegisters = Registers->Buffer;
}

static
VOID
RtlpGetUnwindLimits(ULONG_PTR Sp, PULONG_PTR Low, PULONG_PTR High)
{
    RtlpGetStackLimits(Low, High);
    if (Sp < *Low || Sp >= *High)
        RtlpHandleDpcStackException((PEXCEPTION_REGISTRATION_RECORD)Sp, Sp, Low, High);
}

static
BOOLEAN
RtlpUnwindFrame(
    PDISPATCHER_CONTEXT Dispatcher,
    PCONTEXT Context,
    ULONG_PTR Low,
    ULONG_PTR High)
{
    ULONG_PTR Sp = Context->Sp;
    ULONG_PTR Pc = Context->Pc;

    if ((Sp & 15) || Sp < Low || Sp >= High || (Pc & 3))
        return FALSE;

    /* A return address may belong to the next function or epilogue. */
    Dispatcher->ControlPc = Pc;
    Dispatcher->ControlPcIsUnwound = !!(Context->ContextFlags & CONTEXT_ARM64_UNWOUND_TO_CALL);
    if (Dispatcher->ControlPcIsUnwound)
        Pc -= 4;
    Dispatcher->ScopeIndex = 0;
    Dispatcher->ImageBase = 0;
    Dispatcher->FunctionEntry = RtlLookupFunctionEntry(Pc, &Dispatcher->ImageBase, Dispatcher->HistoryTable);
    if (!RtlpVirtualUnwind(
            Dispatcher->ImageBase, Pc, Dispatcher->FunctionEntry, Context, &Dispatcher->HandlerData,
            &Dispatcher->LanguageHandler, NULL, Low, High))
        return FALSE;

    Dispatcher->EstablisherFrame = Context->Sp;
    return !(Context->Sp & 15) && Context->Sp >= Sp && Context->Sp <= High &&
           (Context->Sp != Sp || Context->Pc != Dispatcher->ControlPc);
}

static
BOOLEAN
RtlpWalkExceptionFrames(
    PEXCEPTION_RECORD Record,
    PCONTEXT Context,
    PUNWIND_HISTORY_TABLE History,
    BOOLEAN Unwind,
    ULONG_PTR TargetFrame,
    ULONG_PTR TargetPc,
    ULONG_PTR ReturnValue)
{
    DISPATCHER_CONTEXT Dispatcher;
    DISPATCHER_CONTEXT_NONVOLREG_ARM64 Registers;
    EXCEPTION_DISPOSITION Disposition;
    ULONG_PTR Low, High, NestedFrame = 0;
    CONTEXT Next = *Context;

    RtlpGetUnwindLimits(Next.Sp, &Low, &High);
    if (TargetFrame && (TargetFrame < Low || TargetFrame > High || (TargetFrame & 15)))
        RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);

    Dispatcher.HistoryTable = History;
    Dispatcher.TargetPc = TargetPc;
    Dispatcher.ContextRecord = Unwind ? Context : &Next;

    while (Next.Pc && Next.Sp != High)
    {
        RtlpSaveNonVolatileRegisters(&Dispatcher, &Registers, &Next);
        if (!RtlpUnwindFrame(&Dispatcher, &Next, Low, High))
        {
            if (Unwind)
                RtlRaiseStatus(STATUS_BAD_STACK);
            Record->ExceptionFlags |= EXCEPTION_STACK_INVALID;
            return FALSE;
        }

        if (TargetFrame && Next.Sp > TargetFrame)
            RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);

        if (NestedFrame && Next.Sp >= NestedFrame)
        {
            Record->ExceptionFlags &= ~EXCEPTION_NESTED_CALL;
            NestedFrame = 0;
        }

        if (Dispatcher.LanguageHandler)
        {
            RtlpCheckLogException(Record, &Next, &Dispatcher, sizeof(Dispatcher));
            do
            {
                if (Unwind)
                {
                    if (TargetFrame == Dispatcher.EstablisherFrame)
                        Record->ExceptionFlags |= EXCEPTION_TARGET_UNWIND;
                    Context->X0 = ReturnValue;
                }

                Disposition = RtlpExecuteHandler(Record, (PVOID)Dispatcher.EstablisherFrame, Context, &Dispatcher);
                Record->ExceptionFlags &= ~(EXCEPTION_TARGET_UNWIND | EXCEPTION_COLLIDED_UNWIND);
                if (!Unwind && Disposition == ExceptionContinueExecution)
                {
                    if (Record->ExceptionFlags & EXCEPTION_NONCONTINUABLE)
                        RtlRaiseStatus(STATUS_NONCONTINUABLE_EXCEPTION);
                    return TRUE;
                }
                if (!Unwind && Disposition == ExceptionNestedException)
                {
                    Record->ExceptionFlags |= EXCEPTION_NESTED_CALL;
                    NestedFrame = max(NestedFrame, Dispatcher.EstablisherFrame);
                    break;
                }
                if (Disposition == ExceptionContinueSearch)
                    break;

                if (!Unwind || Disposition != ExceptionCollidedUnwind)
                    RtlRaiseStatus(STATUS_INVALID_DISPOSITION);

                *Context = Next = *Dispatcher.ContextRecord;
                Dispatcher.ContextRecord = Context;
                RtlpSaveNonVolatileRegisters(&Dispatcher, &Registers, Context);
                if (!RtlpVirtualUnwind(
                        Dispatcher.ImageBase, Dispatcher.ControlPc - 4 * Dispatcher.ControlPcIsUnwound,
                        Dispatcher.FunctionEntry, &Next, &Dispatcher.HandlerData, &Dispatcher.LanguageHandler, NULL,
                        Low, High))
                    RtlRaiseStatus(STATUS_BAD_FUNCTION_TABLE);
                Record->ExceptionFlags |= EXCEPTION_COLLIDED_UNWIND;
            } while (TRUE);
        }

        if (Unwind)
        {
            /* The target resumes in the function, before its frame is popped. */
            if (Next.Sp == TargetFrame)
            {
                if (Record->ExceptionCode != STATUS_UNWIND_CONSOLIDATE)
                    Context->Pc = TargetPc;
                else if (Record->ExceptionInformation[10] == ULONG64_MAX)
                    Record->ExceptionInformation[10] = (ULONG_PTR)Dispatcher.NonVolatileRegisters;
                Context->X0 = ReturnValue;
                RtlRestoreContext(Context, Record);
            }
            *Context = Next;
        }
    }

    if (Unwind)
    {
        if (TargetFrame)
            RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);
        RtlRaiseStatus(ZwRaiseException(Record, Context, FALSE));
    }
    return FALSE;
}

BOOLEAN
NTAPI
RtlDispatchException(
    _In_ PEXCEPTION_RECORD ExceptionRecord,
    _Inout_ PCONTEXT ContextRecord)
{
    UNWIND_HISTORY_TABLE History = {0};
    BOOLEAN Handled;

    Handled = RtlCallVectoredExceptionHandlers(ExceptionRecord, ContextRecord);
    if (!Handled)
        Handled = RtlpWalkExceptionFrames(ExceptionRecord, ContextRecord, &History, FALSE, 0, 0, 0);

    RtlCallVectoredContinueHandlers(ExceptionRecord, ContextRecord);
    return Handled;
}

VOID
NTAPI
RtlUnwindEx(
    _In_opt_ PVOID TargetFrame,
    _In_opt_ PVOID TargetPc,
    _In_opt_ PEXCEPTION_RECORD ExceptionRecord,
    _In_ PVOID ReturnValue,
    _In_ PCONTEXT ContextRecord,
    _In_opt_ PUNWIND_HISTORY_TABLE HistoryTable)
{
    EXCEPTION_RECORD LocalRecord;

    RtlCaptureContext(ContextRecord);
    if (!ExceptionRecord)
    {
        LocalRecord.ExceptionCode = STATUS_UNWIND;
        LocalRecord.ExceptionRecord = NULL;
        LocalRecord.ExceptionAddress = (PVOID)ContextRecord->Pc;
        LocalRecord.NumberParameters = 0;
        ExceptionRecord = &LocalRecord;
    }

    ExceptionRecord->ExceptionFlags = EXCEPTION_UNWINDING;
    if (!TargetFrame)
        ExceptionRecord->ExceptionFlags |= EXCEPTION_EXIT_UNWIND;

    RtlpWalkExceptionFrames(
        ExceptionRecord, ContextRecord, HistoryTable, TRUE, (ULONG_PTR)TargetFrame, (ULONG_PTR)TargetPc,
        (ULONG_PTR)ReturnValue);
}

VOID
NTAPI
RtlUnwind(
    _In_opt_ PVOID TargetFrame,
    _In_opt_ PVOID TargetPc,
    _In_opt_ PEXCEPTION_RECORD ExceptionRecord,
    _In_ PVOID ReturnValue)
{
    CONTEXT Context;

    RtlUnwindEx(TargetFrame, TargetPc, ExceptionRecord, ReturnValue, &Context, NULL);
}

EXCEPTION_DISPOSITION
__cdecl
__C_specific_handler(
    _In_ PEXCEPTION_RECORD Record,
    _In_ PVOID Frame,
    _Inout_ PCONTEXT Context,
    _Inout_ PDISPATCHER_CONTEXT Dispatcher)
{
    EXCEPTION_POINTERS Pointers = {Record, Context};
    PSCOPE_TABLE Table = Dispatcher->HandlerData;
    ULONG_PTR Base = Dispatcher->ImageBase;
    ULONG_PTR Pc = Dispatcher->ControlPc - Base;
    ULONG_PTR Target = Dispatcher->TargetPc - Base;
    ULONG i, Jump, Handler;
    LONG Result;

    if (Dispatcher->ControlPcIsUnwound)
        Pc -= 4;

    while (Dispatcher->ScopeIndex < Table->Count)
    {
        i = Dispatcher->ScopeIndex++;
        if (Pc < Table->ScopeRecord[i].BeginAddress || Pc >= Table->ScopeRecord[i].EndAddress)
            continue;
        Jump = Table->ScopeRecord[i].JumpTarget;
        Handler = Table->ScopeRecord[i].HandlerAddress;

        if (Record->ExceptionFlags & EXCEPTION_UNWIND)
        {
            if ((Record->ExceptionFlags & EXCEPTION_TARGET_UNWIND) &&
                ((Target >= Table->ScopeRecord[i].BeginAddress && Target < Table->ScopeRecord[i].EndAddress) ||
                 (Jump && Target == Jump)))
                break;
            if (!Jump)
                RtlpCallFilter((PVOID)TRUE, Dispatcher->NonVolatileRegisters, Base + Handler);
        }
        else if (Jump)
        {
            Result = Handler == EXCEPTION_EXECUTE_HANDLER
                         ? EXCEPTION_EXECUTE_HANDLER
                         : RtlpCallFilter(&Pointers, Dispatcher->NonVolatileRegisters, Base + Handler);
            if (Result < 0)
                return ExceptionContinueExecution;
            if (Result > 0)
                RtlUnwindEx(
                    Frame, (PVOID)(Base + Jump), Record, UlongToPtr(Record->ExceptionCode), Dispatcher->ContextRecord,
                    Dispatcher->HistoryTable);
        }
    }
    return ExceptionContinueSearch;
}

ULONG
NTAPI
RtlWalkFrameChain(
    _Out_writes_(Count - (Flags >> RTL_STACK_WALKING_MODE_FRAMES_TO_SKIP_SHIFT)) PVOID *Callers,
    _In_ ULONG Count,
    _In_ ULONG Flags)
{
    CONTEXT Context;
    DISPATCHER_CONTEXT Dispatcher;
    ULONG_PTR Low, High;
    ULONG Skip = Flags >> RTL_STACK_WALKING_MODE_FRAMES_TO_SKIP_SHIFT;
    ULONG i = 0;
    BOOLEAN UserFrames = (Flags & 1) && RtlpGetMode() == KernelMode;
    PULONG_PTR Frame;

    RtlCaptureContext(&Context);
    Dispatcher.HistoryTable = NULL;

    _SEH2_TRY
    {
        if (Flags & 1)
        {
            if (!RtlpGetUserStackLimits(&Context, &Low, &High))
                _SEH2_YIELD(return 0);
        }
        else
        {
            RtlpGetUnwindLimits(Context.Sp, &Low, &High);
        }

        while (i < Count)
        {
            if (UserFrames)
            {
                /* Kernel module lookup cannot resolve a user image's unwind data. */
                if ((Context.Fp & 7) || Context.Fp < Context.Sp || Context.Fp > High ||
                    High - Context.Fp < 2 * sizeof(ULONG_PTR))
                    break;
                Frame = (PULONG_PTR)Context.Fp;
                Context.Sp = Context.Fp + 2 * sizeof(ULONG_PTR);
                Context.Fp = Frame[0];
                Context.Pc = RtlpStripPac(Frame[1]);
                if (Context.Pc > (ULONG_PTR)MmHighestUserAddress)
                    break;
            }
            else if (!RtlpUnwindFrame(&Dispatcher, &Context, Low, High))
            {
                break;
            }
            if (!Context.Pc || (Context.Pc & 3))
                break;
            if (i >= Skip)
                Callers[i - Skip] = (PVOID)Context.Pc;
            i++;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        i = 0;
    }
    _SEH2_END;
    return i > Skip ? i - Skip : 0;
}

#undef RtlGetCallersAddress
VOID
NTAPI
RtlGetCallersAddress(
    _Out_opt_ PVOID *CallersAddress,
    _Out_opt_ PVOID *CallersCaller)
{
    PVOID Frames[2] = {NULL, NULL};

    RtlWalkFrameChain(Frames, 4, 2 << RTL_STACK_WALKING_MODE_FRAMES_TO_SKIP_SHIFT);
    if (CallersAddress)
        *CallersAddress = Frames[0];
    if (CallersCaller)
        *CallersCaller = Frames[1];
}
