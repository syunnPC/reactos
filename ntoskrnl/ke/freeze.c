/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ke/freeze.c
 * PURPOSE:         Routines for freezing and unfreezing processors for
 *                  kernel debugger synchronization.
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 *                  Copyright 2023-2024 Timo Kreuzer <timo.kreuzer@reactos.org> (MIT)
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

/* Freeze data */
KIRQL KiOldIrql;
ULONG KiFreezeFlag;

#if defined(_M_IX86) || defined(_M_AMD64) || defined(_M_ARM64) || defined(_M_IA64)
/*

 IpiFrozen state graph (based on Windows behavior):

    +-----------------+     Freeze request      +-----------------+
    | RUNNING         |------------------------>| TARGET_FREEZE   |
    +-----------------+<---------               +-----------------+
            |^                  | Resume                |
     Freeze || Thaw        +-----------+ Thaw request   | Freeze IPI
            v|             | THAW      |<-----------\   v
    +-----------------+    +-----------+        +-----------------+
    | OWNER + ACTIVE  |         ^               | FROZEN          |
    +-----------------+         |               +-----------------+
            ^                   |                       ^
            | Kd proc switch    |                       | Kd proc switch
            v                   |                       v
    +-----------------+         |               +-----------------+
    | OWNER           |---------+               | FROZEN + ACTIVE |
    +-----------------+ Thaw request            +-----------------+

 */

extern ULONG KeBugCheckActive;
static PKPRCB volatile KiFreezeOwner;
static ULONG KiFreezeDepth;
static KAFFINITY KiFreezeTargets;

VOID
KiFreezeTarget(
    _In_ PKPRCB CurrentPrcb)
{
    /* The debugger may inspect the saved context as soon as it sees FROZEN. */
    KeMemoryBarrier();
    if (InterlockedCompareExchange((PLONG)&CurrentPrcb->IpiFrozen,
                                   IPI_FROZEN_STATE_FROZEN,
                                   IPI_FROZEN_STATE_TARGET_FREEZE) != IPI_FROZEN_STATE_TARGET_FREEZE)
        return;

    /* Wait for the freeze owner to release us */
    while (CurrentPrcb->IpiFrozen != IPI_FROZEN_STATE_THAW)
    {
        /* Check for Kd processor switch */
        if (CurrentPrcb->IpiFrozen & IPI_FROZEN_FLAG_ACTIVE)
        {
            KCONTINUE_STATUS ContinueStatus;

            /* Enter the debugger */
            ContinueStatus = KdReportProcessorChange();

            /* Set the state back to frozen */
            CurrentPrcb->IpiFrozen = IPI_FROZEN_STATE_FROZEN;

            /* If the status is ContinueSuccess, we need to release the freeze owner */
            if (ContinueStatus == ContinueSuccess)
            {
                /* Release the freeze owner */
                KiFreezeOwner->IpiFrozen = IPI_FROZEN_STATE_THAW;
            }
        }

        YieldProcessor();
        KeMemoryBarrier();
    }

    KeMemoryBarrier();
}

VOID
KiCheckForFreeze(VOID)
{
#ifndef _M_AMD64
    /* Maskable freeze IPIs cannot interrupt a contender at HIGH_LEVEL. */
    if (KeGetCurrentPrcb()->IpiFrozen == IPI_FROZEN_STATE_TARGET_FREEZE)
    {
        BOOLEAN Enable = KeDisableInterrupts();
        KiProcessorFreezeHandler(NULL, NULL);
        KeRestoreInterrupts(Enable);
    }
#endif
}

VOID
NTAPI
KxFreezeExecution(
    VOID)
{
    PKPRCB CurrentPrcb = KeGetCurrentPrcb();

    /* Avoid blocking on recursive debug action */
    if (KiFreezeOwner == CurrentPrcb)
    {
        ++KiFreezeDepth;
        return;
    }

    /* Try to acquire the freeze owner */
    while (InterlockedCompareExchangePointer((PVOID *)&KiFreezeOwner, CurrentPrcb, NULL))
    {
        while (KiFreezeOwner != NULL)
        {
            KiCheckForFreeze();
            YieldProcessor();
            KeMemoryBarrier();
        }
    }

    KiFreezeDepth = 1;
    /* We are the owner now and active */
    CurrentPrcb->IpiFrozen = IPI_FROZEN_STATE_OWNER | IPI_FROZEN_FLAG_ACTIVE;

    KiFreezeTargets = KeActiveProcessors & ~CurrentPrcb->SetMember;

    for (ULONG i = 0; i < KeNumberProcessors; i++)
    {
        PKPRCB TargetPrcb = KiProcessorBlock[i];
        if (KiFreezeTargets & AFFINITY_MASK(i))
        {
            /* Only the active processor is allowed to change IpiFrozen */
            ASSERT(TargetPrcb->IpiFrozen == IPI_FROZEN_STATE_RUNNING);

            /* Request target to freeze */
            TargetPrcb->IpiFrozen = IPI_FROZEN_STATE_TARGET_FREEZE;
        }
    }

    /* Send the freeze IPI */
    KeMemoryBarrier();
    if (KiFreezeTargets)
        KiIpiSend(KiFreezeTargets, IPI_FREEZE);

    /* Wait for all targets to be frozen */
    for (ULONG i = 0; i < KeNumberProcessors; i++)
    {
        PKPRCB TargetPrcb = KiProcessorBlock[i];
        if (KiFreezeTargets & AFFINITY_MASK(i))
        {
            ULONG Retries = 1000000;
            while (TargetPrcb->IpiFrozen != IPI_FROZEN_STATE_FROZEN)
            {
                /* A failed CPU must not prevent a crash dump. */
                if (KeBugCheckActive && !--Retries)
                {
                    if (InterlockedCompareExchange((PLONG)&TargetPrcb->IpiFrozen,
                                                   IPI_FROZEN_STATE_RUNNING,
                                                   IPI_FROZEN_STATE_TARGET_FREEZE) == IPI_FROZEN_STATE_TARGET_FREEZE)
                        KiFreezeTargets &= ~AFFINITY_MASK(i);
                    break;
                }
                YieldProcessor();
                KeMemoryBarrier();
            }
        }
    }

    KeMemoryBarrier();
}

VOID
NTAPI
KxThawExecution(
    VOID)
{
    PKPRCB CurrentPrcb = KeGetCurrentPrcb();
    ASSERT(CurrentPrcb->IpiFrozen & IPI_FROZEN_FLAG_ACTIVE);
    if (--KiFreezeDepth)
        return;

    KeMemoryBarrier();
    for (ULONG i = 0; i < KeNumberProcessors; i++)
    {
        PKPRCB TargetPrcb = KiProcessorBlock[i];
        if (KiFreezeTargets & AFFINITY_MASK(i))
        {
            /* Make sure they are still frozen */
            ASSERT(TargetPrcb->IpiFrozen == IPI_FROZEN_STATE_FROZEN);

            /* Request target to thaw */
            TargetPrcb->IpiFrozen = IPI_FROZEN_STATE_THAW;
        }
    }

    /* Wait for all targets to be running */
    for (ULONG i = 0; i < KeNumberProcessors; i++)
    {
        PKPRCB TargetPrcb = KiProcessorBlock[i];
        if (KiFreezeTargets & AFFINITY_MASK(i))
        {
            /* Wait for the target to be running again */
            while (TargetPrcb->IpiFrozen != IPI_FROZEN_STATE_RUNNING)
            {
                YieldProcessor();
                KeMemoryBarrier();
            }
        }
    }

    /* We are running again now */
    CurrentPrcb->IpiFrozen = IPI_FROZEN_STATE_RUNNING;

    KiFreezeTargets = 0;
    /* Release the freeze owner */
    InterlockedExchangePointer((PVOID *)&KiFreezeOwner, NULL);
}

KCONTINUE_STATUS
NTAPI
KxSwitchKdProcessor(
    _In_ ULONG ProcessorIndex)
{
    PKPRCB CurrentPrcb = KeGetCurrentPrcb();
    PKPRCB TargetPrcb;

    /* Make sure that the processor index is valid */
    if (ProcessorIndex >= KeNumberProcessors ||
        !((KiFreezeTargets | KiFreezeOwner->SetMember) & AFFINITY_MASK(ProcessorIndex)))
        return ContinueError;

    /* We are no longer active */
    ASSERT(CurrentPrcb->IpiFrozen & IPI_FROZEN_FLAG_ACTIVE);
    CurrentPrcb->IpiFrozen &= ~IPI_FROZEN_FLAG_ACTIVE;

    /* Inform the target processor that it's his turn now */
    TargetPrcb = KiProcessorBlock[ProcessorIndex];
    TargetPrcb->IpiFrozen |= IPI_FROZEN_FLAG_ACTIVE;

    /* If we are not the freeze owner, we return back to the freeze loop */
    if (KiFreezeOwner != CurrentPrcb)
    {
        return ContinueNextProcessor;
    }

    /* Loop until it's our turn again */
    while (CurrentPrcb->IpiFrozen == IPI_FROZEN_STATE_OWNER)
    {
        YieldProcessor();
        KeMemoryBarrier();
    }

    /* Check if we have been thawed */
    if (CurrentPrcb->IpiFrozen == IPI_FROZEN_STATE_THAW)
    {
        /* Another CPU has completed, we can leave the debugger now */
        KdpDprintf("[%u] KxSwitchKdProcessor: ContinueSuccess\n", KeGetCurrentProcessorNumber());
        CurrentPrcb->IpiFrozen = IPI_FROZEN_STATE_OWNER | IPI_FROZEN_FLAG_ACTIVE;
        return ContinueSuccess;
    }

    /* We have been reselected, return to Kd to continue in the debugger */
    ASSERT(CurrentPrcb->IpiFrozen == (IPI_FROZEN_STATE_OWNER | IPI_FROZEN_FLAG_ACTIVE));

    return ContinueProcessorReselected;
}
#endif

/* FUNCTIONS ******************************************************************/

BOOLEAN
NTAPI
KeFreezeExecution(IN PKTRAP_FRAME TrapFrame,
                  IN PKEXCEPTION_FRAME ExceptionFrame)
{
    BOOLEAN Enable;
    KIRQL OldIrql;

#ifndef CONFIG_SMP
    UNREFERENCED_PARAMETER(TrapFrame);
    UNREFERENCED_PARAMETER(ExceptionFrame);
#endif

    /* Disable interrupts, get previous state and set the freeze flag */
    Enable = KeDisableInterrupts();

#ifndef CONFIG_SMP
    /* Raise IRQL if we have to */
    OldIrql = KeGetCurrentIrql();
    if (OldIrql < DISPATCH_LEVEL)
        OldIrql = KeRaiseIrqlToDpcLevel();
#else
    /* Raise IRQL to HIGH_LEVEL */
    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
#endif

#ifdef CONFIG_SMP
    /* Architecture specific freeze code */
    KxFreezeExecution();
    if (KiFreezeDepth > 1)
        return Enable;
#endif

    /* Save the old IRQL to be restored on unfreeze */
    KiFreezeFlag = 4;
    KiOldIrql = OldIrql;

    /* Return whether interrupts were enabled */
    return Enable;
}

VOID
NTAPI
KeThawExecution(IN BOOLEAN Enable)
{
    KIRQL OldIrql = KiOldIrql;

#ifdef CONFIG_SMP
    if (KiFreezeDepth > 1)
    {
        KxThawExecution();
        KeRestoreInterrupts(Enable);
        return;
    }
    KiFreezeFlag = 0;
    KxThawExecution();
#else
    KiFreezeFlag = 0;
#endif

    /* Cleanup CPU caches */
    KeFlushCurrentTb();

    /* Restore the old IRQL */
#ifndef CONFIG_SMP
    if (OldIrql < DISPATCH_LEVEL)
#endif
    KeLowerIrql(OldIrql);

    /* Re-enable interrupts */
    KeRestoreInterrupts(Enable);
}
