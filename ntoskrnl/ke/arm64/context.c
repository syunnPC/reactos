/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 thread and processor contexts
 */

#include <ntoskrnl.h>

VOID
NTAPI
KeContextToTrapFrame(
    _In_ PCONTEXT Context,
    _Inout_ PKEXCEPTION_FRAME Exception,
    _Inout_ PKTRAP_FRAME Trap,
    _In_ ULONG Flags,
    _In_ KPROCESSOR_MODE Mode)
{
    Flags &= ~CONTEXT_ARM64;
    if (Flags & CONTEXT_INTEGER)
    {
        RtlCopyMemory(Trap->X, Context->X, 18 * sizeof(ULONG64));
        RtlCopyMemory(&Exception->X19, &Context->X19, 10 * sizeof(ULONG64));
    }
    if (Flags & CONTEXT_X18)
        Trap->X18 = Context->X18;

    if (Flags & CONTEXT_CONTROL)
    {
        Trap->Pc = Context->Pc;
        Trap->Sp = Context->Sp;
        Trap->Fp = Context->Fp;
        Trap->Lr = Context->Lr;
        Trap->Spsr = Mode == UserMode ? Context->Cpsr & 0xF0000000 : Context->Cpsr;
    }

    if (Flags & CONTEXT_FLOATING_POINT)
    {
        RtlCopyMemory(Exception->V, Context->V, sizeof(Context->V));
        Exception->Fpcr = Context->Fpcr;
        Exception->Fpsr = Context->Fpsr;
    }
}

VOID
NTAPI
KeTrapFrameToContext(
    _In_ PKTRAP_FRAME Trap,
    _In_ PKEXCEPTION_FRAME Exception,
    _Inout_ PCONTEXT Context)
{
    ULONG Flags = Context->ContextFlags & ~CONTEXT_ARM64;

    if (Flags & CONTEXT_INTEGER)
    {
        RtlCopyMemory(Context->X, Trap->X, 18 * sizeof(ULONG64));
        RtlCopyMemory(&Context->X19, &Exception->X19, 10 * sizeof(ULONG64));
    }
    if (Flags & CONTEXT_X18)
        Context->X18 = Trap->X18;

    if (Flags & CONTEXT_CONTROL)
    {
        Context->Pc = Trap->Pc;
        Context->Sp = Trap->Sp;
        Context->Fp = Trap->Fp;
        Context->Lr = Trap->Lr;
        Context->Cpsr = Trap->Spsr;
    }

    if (Flags & CONTEXT_FLOATING_POINT)
    {
        RtlCopyMemory(Context->V, Exception->V, sizeof(Context->V));
        Context->Fpcr = Exception->Fpcr;
        Context->Fpsr = Exception->Fpsr;
    }
}

VOID
KiGetTrapContext(
    _In_ PKTRAP_FRAME Trap,
    _Inout_ PCONTEXT Context)
{
    KeTrapFrameToContext(Trap, (PKEXCEPTION_FRAME)Trap - 1, Context);
}

VOID
KiSetTrapContext(
    _Inout_ PKTRAP_FRAME Trap,
    _In_ PCONTEXT Context,
    _In_ KPROCESSOR_MODE Mode)
{
    KeContextToTrapFrame(
        Context, (PKEXCEPTION_FRAME)Trap - 1, Trap, Context->ContextFlags, KiUserTrap(Trap) ? UserMode : Mode);
}

VOID
NTAPI
KiSaveProcessorState(PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception)
{
    PKPROCESSOR_STATE State = &KeGetCurrentPrcb()->ProcessorState;
    if (Trap)
    {
        State->ContextFrame.ContextFlags = CONTEXT_FULL | CONTEXT_X18;
        KeTrapFrameToContext(Trap, Exception, &State->ContextFrame);
    }
    else
    {
        /* A processor polling for freeze has no interrupt frame. */
        RtlCaptureContext(&State->ContextFrame);
    }
    KiSaveProcessorControlState(State);
}

VOID
NTAPI
KiRestoreProcessorState(PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception)
{
    PKPROCESSOR_STATE State = &KeGetCurrentPrcb()->ProcessorState;
    KiRestoreProcessorControlState(State);
    if (Trap)
    {
        KeContextToTrapFrame(
            &State->ContextFrame, Exception, Trap, State->ContextFrame.ContextFlags, KiGetPreviousMode(Trap));
    }
}
