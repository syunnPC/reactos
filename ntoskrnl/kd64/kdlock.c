/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/kd64/kdlock.c
 * PURPOSE:         KD64 Port Lock and Breakin Support
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* PRIVATE FUNCTIONS *********************************************************/

VOID
NTAPI
KdpPortLock(VOID)
{
    /* Acquire the lock */
    KiAcquireSpinLock(&KdpDebuggerLock);
}

#ifdef _M_AMD64
static BOOLEAN
KdpTryPortLock(VOID)
{
    /* KdPollBreakIn has interrupts disabled, even when invoked at boot
     * below DISPATCH_LEVEL. Keep CR8 unchanged across serial port I/O. */
    ASSERT(!(__readeflags() & EFLAGS_INTERRUPT_MASK));
#if defined(CONFIG_SMP) || DBG
    if (KdpDebuggerLock)
        return FALSE;
#endif
#ifdef CONFIG_SMP
    if (InterlockedBitTestAndSet((PLONG)&KdpDebuggerLock, 0))
        return FALSE;
#endif
    KeMemoryBarrierWithoutFence();
#if DBG
    /* Match KxReleaseSpinLock's ownership check in KdpPortUnlock. */
    KdpDebuggerLock = (KSPIN_LOCK)KeGetCurrentThread() | 1;
#endif
    return TRUE;
}
#endif

VOID
NTAPI
KdpPortUnlock(VOID)
{
    /* Release the lock */
    KiReleaseSpinLock(&KdpDebuggerLock);
}

BOOLEAN
NTAPI
KdpPollBreakInWithPortLock(VOID)
{
    BOOLEAN DoBreak = FALSE;

    /* First make sure that KD is enabled */
    if (KdDebuggerEnabled)
    {
        /* Check if a CTRL-C is in the queue */
        if (KdpContext.KdpControlCPending)
        {
            /* Set it and prepare for break */
            DoBreak = TRUE;
            KdpContext.KdpControlCPending = FALSE;
        }
        else
        {
            /* Now get a packet */
            if (KdReceivePacket(PACKET_TYPE_KD_POLL_BREAKIN,
                                NULL,
                                NULL,
                                NULL,
                                NULL) == KdPacketReceived)
            {
                /* Successful breakin */
                DoBreak = TRUE;
            }
        }
    }

    /* Tell the caller to do a break */
    return DoBreak;
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 */
BOOLEAN
NTAPI
KdPollBreakIn(VOID)
{
    BOOLEAN DoBreak = FALSE, Enable;

    /* First make sure that KD is enabled */
    if (KdDebuggerEnabled)
    {
        /* Disable interrupts */
        Enable = KeDisableInterrupts();

        /* Check if a CTRL-C is in the queue */
        if (KdpContext.KdpControlCPending)
        {
            /* Set it and prepare for break */
            KdpControlCPressed = TRUE;
            DoBreak = TRUE;
            KdpContext.KdpControlCPending = FALSE;
        }
        else
        {
#ifndef _M_AMD64
            KIRQL OldIrql;

            /* Try to acquire the lock */
            KeRaiseIrql(HIGH_LEVEL, &OldIrql);
            if (KeTryToAcquireSpinLockAtDpcLevel(&KdpDebuggerLock))
#else
            if (KdpTryPortLock())
#endif
            {
                /* Now get a packet */
                if (KdReceivePacket(PACKET_TYPE_KD_POLL_BREAKIN,
                                    NULL,
                                    NULL,
                                    NULL,
                                    NULL) == KdPacketReceived)
                {
                    /* Successful breakin */
                    DoBreak = TRUE;
                    KdpControlCPressed = TRUE;
                }

                /* Let go of the port */
                KdpPortUnlock();
            }
#ifndef _M_AMD64
            KeLowerIrql(OldIrql);
#endif
        }

        /* Re-enable interrupts */
        KeRestoreInterrupts(Enable);
    }

    /* Tell the caller to do a break */
    return DoBreak;
}
