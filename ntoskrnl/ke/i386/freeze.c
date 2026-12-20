/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Processor freeze support for i386
 * COPYRIGHT:
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

VOID KiFreezeTarget(_In_ PKPRCB CurrentPrcb);

VOID
NTAPI
KiRestoreProcessorState(
    _Out_ PKTRAP_FRAME TrapFrame,
    _Out_ PKEXCEPTION_FRAME ExceptionFrame)
{
    PKPROCESSOR_STATE State = &KeGetCurrentPrcb()->ProcessorState;

    KeContextToTrapFrame(&State->ContextFrame, NULL, TrapFrame,
                         State->ContextFrame.ContextFlags, KiUserTrap(TrapFrame) ? UserMode : KernelMode);
    KiRestoreProcessorControlState(State);
}

BOOLEAN
KiProcessorFreezeHandler(
    _In_opt_ PKTRAP_FRAME TrapFrame,
    _In_opt_ PKEXCEPTION_FRAME ExceptionFrame)
{
    PKPRCB CurrentPrcb = KeGetCurrentPrcb();

    /* Make sure this is a freeze request */
    if (CurrentPrcb->IpiFrozen != IPI_FROZEN_STATE_TARGET_FREEZE)
    {
        /* Not a freeze request, return FALSE to signal it is unhandled */
        return FALSE;
    }

    if (TrapFrame)
    {
        KiSaveProcessorState(TrapFrame, ExceptionFrame);
    }
    else
    {
        RtlCaptureContext(&CurrentPrcb->ProcessorState.ContextFrame);
        KiSaveProcessorControlState(&CurrentPrcb->ProcessorState);
    }
    KiFreezeTarget(CurrentPrcb);

    /* Restore the processor state */
    if (TrapFrame)
        KiRestoreProcessorState(TrapFrame, ExceptionFrame);

    KeMemoryBarrier();
    CurrentPrcb->IpiFrozen = IPI_FROZEN_STATE_RUNNING;

    /* Return TRUE to signal that we handled the freeze */
    return TRUE;
}
