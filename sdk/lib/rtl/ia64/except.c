/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 NT exception dispatch and unwinding
 */

#include <rtl.h>
#include "unwind.h"

EXCEPTION_DISPOSITION RtlpExecuteHandler(
    PDISPATCHER_CONTEXT, ULONG, PEXCEPTION_RECORD, PCONTEXT, PPLABEL_DESCRIPTOR);

C_ASSERT(FIELD_OFFSET(DISPATCHER_CONTEXT, EstablisherFrame) == 24);

typedef struct
{
    ULONG Count;
    struct
    {
        ULONG BeginAddress, EndAddress, HandlerAddress, JumpTarget;
    } ScopeRecord[1];
} SCOPE_TABLE;

DECLSPEC_NORETURN VOID
RtlpResumeFrame(PCONTEXT Context, ULONG64 Bsp, ULONG64 Pfs);

C_ASSERT(FIELD_OFFSET(CONTEXT, FltS0) == 144);
C_ASSERT(FIELD_OFFSET(CONTEXT, StFPSR) == 2160);
C_ASSERT(FIELD_OFFSET(CONTEXT, IntNats) == 2416);
C_ASSERT(FIELD_OFFSET(CONTEXT, ApUNAT) == 2496);
C_ASSERT(FIELD_OFFSET(CONTEXT, StIIP) == 2584);

VOID
NTAPI
RtlRestoreContext(
    PCONTEXT Context,
    PEXCEPTION_RECORD Record)
{
    ULONG64 Bsp, Pfs;

    if (Record && Record->ExceptionCode == STATUS_UNWIND_CONSOLIDATE && Record->NumberParameters)
    {
        typedef ULONG64(NTAPI * CALLBACK_ROUTINE)(PEXCEPTION_RECORD);
        CALLBACK_ROUTINE Routine = (CALLBACK_ROUTINE)Record->ExceptionInformation[0];
        Context->StIIP = Routine(Record);
    }

    /* An interrupted instruction also needs the original slot and scratch registers. */
    if (Context->ContextFlags & CONTEXT_EXCEPTION_ACTIVE)
        RtlRaiseStatus(ZwContinue(Context, FALSE));

    Bsp = RtlpBspOffset(Context->RsBSP, (Context->StIFS >> 7) & 127);
    Pfs = (Context->StIFS & ((1ULL << 38) - 1)) | (Context->ApEC << 52);
    RtlpResumeFrame(Context, Bsp, Pfs);
}

static
BOOLEAN
RtlpUnwindFrame(
    PDISPATCHER_CONTEXT Dispatcher,
    PCONTEXT Context,
    BOOLEAN ReturnAddress,
    ULONG HandlerType,
    ULONG64 Low,
    ULONG64 High)
{
    ULONG64 Pc = Context->StIIP;
    ULONG64 Sp = Context->IntSp;
    ULONG64 Bsp = Context->RsBSP;
    BOOLEAN Active;

    if ((Sp & 15) || Sp < Low || Sp >= High || (Pc & 15) || (Bsp & 7))
        return FALSE;

    /* br.call saves the bundle following the call. */
    if (ReturnAddress)
        Pc = Pc - 16 + 2;
    else
        Pc += (Context->StIPSR >> 41) & 3;

    Dispatcher->ControlPc = Pc;
    Dispatcher->ImageBase = 0;
    Dispatcher->ScopeIndex = 0;
    Dispatcher->LanguageHandler = NULL;
    Dispatcher->FunctionEntry = RtlpLookupFunctionEntry(
        Pc, &Dispatcher->ImageBase, &Dispatcher->ContextRecord->IntGp, Dispatcher->HistoryTable);
    if (!RtlpVirtualUnwind(
            Dispatcher->ImageBase, Pc, Dispatcher->FunctionEntry, Context, &Active, &Dispatcher->EstablisherFrame, NULL,
            Low, High))
        return FALSE;

    if (Active && HandlerType)
    {
        PULONG64 Info = (PULONG64)(Dispatcher->ImageBase + Dispatcher->FunctionEntry->UnwindInfoAddress);
        if ((*Info >> 32) & HandlerType)
        {
            PULONG64 Handler = Info + 1 + (ULONG)*Info;
            Dispatcher->LanguageHandler = (PVOID)(Dispatcher->ImageBase + *Handler);
            Dispatcher->HandlerData = Handler + 1;
        }
    }

    return Context->IntSp != Sp || Context->RsBSP != Bsp || Context->StIIP != (Pc & ~15ULL);
}

EXCEPTION_DISPOSITION
__cdecl
RtlpHandlerException(
    PEXCEPTION_RECORD Record,
    ULONG64 MemoryStackFp,
    ULONG64 BackingStoreFp,
    PCONTEXT Context,
    PDISPATCHER_CONTEXT Dispatcher,
    ULONG64 GlobalPointer)
{
    PDISPATCHER_CONTEXT Previous = *(PDISPATCHER_CONTEXT *)BackingStoreFp;
    ULONG Flags = *(PULONG64)RtlpBspOffset(BackingStoreFp, 1);

    if (Record->ExceptionFlags & EXCEPTION_UNWIND)
    {
        if (Flags & EXCEPTION_UNWIND)
        {
            *Dispatcher = *Previous;
            return ExceptionCollidedUnwind;
        }
    }
    else if (!(Flags & EXCEPTION_UNWIND))
    {
        Dispatcher->EstablisherFrame = Previous->EstablisherFrame;
        return ExceptionNestedException;
    }
    return ExceptionContinueSearch;
}

static VOID NTAPI RtlpUnwindFromContext(
    FRAME_POINTERS, PVOID, PEXCEPTION_RECORD, PVOID, PCONTEXT, PUNWIND_HISTORY_TABLE);

static
BOOLEAN
RtlpWalkExceptionFrames(
    PEXCEPTION_RECORD Record,
    PCONTEXT Original,
    PCONTEXT Current,
    FRAME_POINTERS Target,
    ULONG64 TargetIp,
    PVOID ReturnValue,
    PUNWIND_HISTORY_TABLE History)
{
    BOOLEAN Unwind = (Record->ExceptionFlags & EXCEPTION_UNWIND) != 0;
    BOOLEAN ReturnAddress = !(Current->ContextFlags & CONTEXT_EXCEPTION_ACTIVE);
    CONTEXT Next;
    DISPATCHER_CONTEXT Dispatcher;
    FRAME_POINTERS *Frame = &Dispatcher.EstablisherFrame;
    EXCEPTION_DISPOSITION Disposition;
    PLABEL_DESCRIPTOR Handler;
    ULONG_PTR Low, High;
    BOOLEAN AtTarget;
    ULONG64 NestedFrame = 0;

    RtlpGetStackLimits(&Low, &High);
    if (Current->IntSp < Low || Current->IntSp >= High)
        RtlpHandleDpcStackException((PVOID)Current->IntSp, Current->IntSp, &Low, &High);

    Dispatcher.ContextRecord = Current;
    Dispatcher.CallerContext = &Next;
    Dispatcher.HistoryTable = History;
    Dispatcher.TargetIp = TargetIp;
    /* An interruption need not share the dispatcher's register stack. */
    Dispatcher.UnwindFromContext = ReturnAddress ? NULL : RtlpUnwindFromContext;
    while (Current->StIIP && Current->IntSp != High)
    {
        Next = *Current;
        if (!RtlpUnwindFrame(
                &Dispatcher, &Next, ReturnAddress, Unwind ? UNW_FLAG_UHANDLER : UNW_FLAG_EHANDLER, Low, High))
        {
            if (Unwind)
                RtlRaiseStatus(STATUS_BAD_STACK);
            Record->ExceptionFlags |= EXCEPTION_STACK_INVALID;
            return FALSE;
        }

        if (NestedFrame && Frame->MemoryStackFp >= NestedFrame)
        {
            NestedFrame = 0;
            Record->ExceptionFlags &= ~EXCEPTION_NESTED_CALL;
        }

ResumeUnwind:
        AtTarget = Target.MemoryStackFp && Frame->MemoryStackFp == Target.MemoryStackFp &&
                   (!Target.BackingStoreFp || Frame->BackingStoreFp == Target.BackingStoreFp);
        if (Target.MemoryStackFp && Frame->MemoryStackFp > Target.MemoryStackFp)
            RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);

        if (Dispatcher.LanguageHandler)
        {
            if (AtTarget)
                Record->ExceptionFlags |= EXCEPTION_TARGET_UNWIND;
            Handler.EntryPoint = (ULONG_PTR)Dispatcher.LanguageHandler;
            Handler.GlobalPointer = Current->IntGp;
            RtlpCheckLogException(Record, Current, &Dispatcher, sizeof(Dispatcher));
            Disposition = RtlpExecuteHandler(&Dispatcher, Record->ExceptionFlags, Record, Original, &Handler);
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
                NestedFrame = max(NestedFrame, Frame->MemoryStackFp);
            }
            else if (Unwind && Disposition == ExceptionCollidedUnwind)
            {
                *Current = *Dispatcher.ContextRecord;
                Next = *Dispatcher.CallerContext;
                Dispatcher.ContextRecord = Current;
                Dispatcher.CallerContext = &Next;
                Dispatcher.TargetIp = TargetIp;
                Record->ExceptionFlags |= EXCEPTION_COLLIDED_UNWIND;
                goto ResumeUnwind;
            }
            else if (Disposition != ExceptionContinueSearch)
                RtlRaiseStatus(STATUS_INVALID_DISPOSITION);
        }

        if (AtTarget)
        {
            Current->StIIP = TargetIp;
            Current->IntV0 = (ULONG_PTR)ReturnValue;
            Current->ContextFlags &= ~CONTEXT_EXCEPTION_ACTIVE;
            RtlRestoreContext(Current, Record);
        }
        *Current = Next;
        ReturnAddress = TRUE;
    }
    if (Unwind)
    {
        if (Target.MemoryStackFp)
            RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);
        RtlRaiseStatus(ZwRaiseException(Record, Current, FALSE));
    }
    return FALSE;
}

BOOLEAN
NTAPI
RtlDispatchException(
    PEXCEPTION_RECORD Record,
    PCONTEXT Context)
{
    UNWIND_HISTORY_TABLE History = {0};
    FRAME_POINTERS Target = {0};
    CONTEXT Current;
    BOOLEAN Handled;

    Handled = RtlCallVectoredExceptionHandlers(Record, Context);
    if (!Handled)
    {
        Current = *Context;
        Handled = RtlpWalkExceptionFrames(Record, Context, &Current, Target, 0, NULL, &History);
    }
    RtlCallVectoredContinueHandlers(Record, Context);
    return Handled;
}

VOID
NTAPI
RtlRaiseException(PEXCEPTION_RECORD Record)
{
    CONTEXT Context;
    DISPATCHER_CONTEXT Dispatcher = {0};
    ULONG_PTR Low, High;

    RtlCaptureContext(&Context);
    RtlpGetStackLimits(&Low, &High);
    Dispatcher.ContextRecord = &Context;
    if (!RtlpUnwindFrame(&Dispatcher, &Context, TRUE, UNW_FLAG_NHANDLER, Low, High))
        RtlRaiseStatus(STATUS_BAD_STACK);
    Record->ExceptionAddress = (PVOID)Context.StIIP;

    if (RtlpCheckForActiveDebugger())
        RtlRaiseStatus(ZwRaiseException(Record, &Context, TRUE));
    else if (!RtlDispatchException(Record, &Context))
        RtlRaiseStatus(ZwRaiseException(Record, &Context, FALSE));
    else
        RtlRestoreContext(&Context, NULL);
}

static
VOID
NTAPI
RtlpUnwindFromContext(
    FRAME_POINTERS Target,
    PVOID TargetIp,
    PEXCEPTION_RECORD Record,
    PVOID ReturnValue,
    PCONTEXT Context,
    PUNWIND_HISTORY_TABLE History)
{
    Record->ExceptionFlags = EXCEPTION_UNWINDING;
    if (!Target.MemoryStackFp)
        Record->ExceptionFlags |= EXCEPTION_EXIT_UNWIND;
    RtlpWalkExceptionFrames(Record, Context, Context, Target, (ULONG_PTR)TargetIp, ReturnValue, History);
}

VOID
NTAPI
RtlUnwindEx(
    FRAME_POINTERS Target,
    PVOID TargetIp,
    PEXCEPTION_RECORD Record,
    PVOID ReturnValue,
    PCONTEXT Context,
    PUNWIND_HISTORY_TABLE History)
{
    EXCEPTION_RECORD LocalRecord = {0};

    RtlCaptureContext(Context);
    if (!Record)
    {
        LocalRecord.ExceptionCode = STATUS_UNWIND;
        LocalRecord.ExceptionAddress = (PVOID)Context->StIIP;
        Record = &LocalRecord;
    }
    RtlpUnwindFromContext(Target, TargetIp, Record, ReturnValue, Context, History);
}

VOID
NTAPI
RtlUnwind(
    PVOID TargetFrame,
    PVOID TargetIp,
    PEXCEPTION_RECORD Record,
    PVOID ReturnValue)
{
    CONTEXT Context;
    FRAME_POINTERS Frame = {(ULONG_PTR)TargetFrame, 0};

    RtlUnwindEx(Frame, TargetIp, Record, ReturnValue, &Context, NULL);
}

EXCEPTION_DISPOSITION
__cdecl
__C_specific_handler(
    PEXCEPTION_RECORD Record,
    ULONG64 MemoryStackFp,
    ULONG64 BackingStoreFp,
    PCONTEXT Context,
    PDISPATCHER_CONTEXT Dispatcher,
    ULONG64 GlobalPointer)
{
    typedef LONG(__cdecl * FILTER)(PEXCEPTION_POINTERS, ULONG64, ULONG64);
    typedef VOID(__cdecl * TERMINATION)(BOOLEAN, ULONG64, ULONG64);
    EXCEPTION_POINTERS Pointers = {Record, Context};
    SCOPE_TABLE *Table = Dispatcher->HandlerData;
    ULONG64 Base = Dispatcher->ImageBase;
    ULONG64 Pc = Dispatcher->ControlPc - Base;
    ULONG64 Target = Dispatcher->TargetIp - Base;
    PLABEL_DESCRIPTOR Handler;
    ULONG i, Jump;
    LONG Result;

    Handler.GlobalPointer = GlobalPointer;
    while (Dispatcher->ScopeIndex < Table->Count)
    {
        i = Dispatcher->ScopeIndex++;
        if (Pc < Table->ScopeRecord[i].BeginAddress || Pc >= Table->ScopeRecord[i].EndAddress)
            continue;

        Jump = Table->ScopeRecord[i].JumpTarget;
        Handler.EntryPoint = Base + Table->ScopeRecord[i].HandlerAddress;
        if (Record->ExceptionFlags & EXCEPTION_UNWIND)
        {
            if ((Record->ExceptionFlags & EXCEPTION_TARGET_UNWIND) &&
                ((Target >= Table->ScopeRecord[i].BeginAddress && Target < Table->ScopeRecord[i].EndAddress) ||
                 (Jump && Target == Jump)))
                break;
            if (!Jump)
                ((TERMINATION)&Handler)(TRUE, MemoryStackFp, BackingStoreFp);
        }
        else if (Jump)
        {
            Result = Table->ScopeRecord[i].HandlerAddress == EXCEPTION_EXECUTE_HANDLER
                         ? EXCEPTION_EXECUTE_HANDLER
                         : ((FILTER)&Handler)(&Pointers, MemoryStackFp, BackingStoreFp);
            if (Result < 0)
                return ExceptionContinueExecution;
            if (Result > 0)
            {
                if (Dispatcher->UnwindFromContext)
                    Dispatcher->UnwindFromContext(
                        Dispatcher->EstablisherFrame, (PVOID)(Base + Jump), Record, UlongToPtr(Record->ExceptionCode),
                        Context, Dispatcher->HistoryTable);
                else
                    RtlUnwindEx(
                        Dispatcher->EstablisherFrame, (PVOID)(Base + Jump), Record, UlongToPtr(Record->ExceptionCode),
                        Dispatcher->ContextRecord, Dispatcher->HistoryTable);
            }
        }
    }

    return ExceptionContinueSearch;
}

ULONG
NTAPI
RtlWalkFrameChain(
    PVOID *Callers,
    ULONG Count,
    ULONG Flags)
{
    DISPATCHER_CONTEXT Dispatcher = {0};
    CONTEXT Context;
    ULONG_PTR Low, High;
    ULONG Skip = Flags >> RTL_STACK_WALKING_MODE_FRAMES_TO_SKIP_SHIFT;
    ULONG i = 0;

    RtlCaptureContext(&Context);
    RtlpGetStackLimits(&Low, &High);
    Dispatcher.ContextRecord = &Context;
    _SEH2_TRY
    {
        while (i < Count && RtlpUnwindFrame(&Dispatcher, &Context, TRUE, UNW_FLAG_NHANDLER, Low, High))
        {
            if (!Context.StIIP || (Context.StIIP & 15))
                break;
            if (i >= Skip)
                Callers[i - Skip] = (PVOID)Context.StIIP;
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
    PVOID *CallersAddress,
    PVOID *CallersCaller)
{
    PVOID Frames[2] = {NULL, NULL};

    RtlWalkFrameChain(Frames, 4, 2 << RTL_STACK_WALKING_MODE_FRAMES_TO_SKIP_SHIFT);
    if (CallersAddress)
        *CallersAddress = Frames[0];
    if (CallersCaller)
        *CallersCaller = Frames[1];
}
