/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ps/win32.c
 * PURPOSE:         Process Manager: Win32K Initialization and Support
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ****************************************************************/

#include <ntoskrnl.h>
#include <winerror.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ******************************************************************/

extern EX_PUSH_LOCK KiServiceTableLock;

/* The image and its entry points are shared. The MM session owns the data. */
static WIN32_SESSION PspWin32Registration;

VOID
NTAPI
PspInitializeWin32Session(PWIN32_SESSION Session)
{
    if (!ReadBooleanAcquire(&PspWin32Registration.Initialized))
        return;

    RtlCopyMemory(Session->ServiceTable, PspWin32Registration.ServiceTable,
                  sizeof(Session->ServiceTable));
    Session->Callouts = PspWin32Registration.Callouts;
    WriteBooleanRelease(&Session->Initialized, TRUE);
}

PVOID
NTAPI
PsGetWin32SessionData(VOID)
{
    PWIN32_SESSION Session = MmGetWin32Session();
    return Session ? Session->UserData : NULL;
}

/* Serialized by the Win32k USER lock during first process initialization. */
NTSTATUS
NTAPI
PsSetWin32SessionData(PVOID Data, VOID (NTAPI *Cleanup)(PVOID))
{
    PWIN32_SESSION Session = MmGetWin32Session();

    if (!Session || !Data || !Cleanup)
        return STATUS_INVALID_PARAMETER;
    if (Session->UserData)
        return STATUS_ALREADY_COMMITTED;

    Session->FreeUserData = Cleanup;
    Session->UserData = Data;
    return STATUS_SUCCESS;
}

/* PRIVATE FUNCTIONS *********************************************************/

NTSTATUS
NTAPI
PsConvertToGuiThread(VOID)
{
    PWIN32_SESSION Session;
    ULONG_PTR NewStack;
    PVOID OldStack;
    PETHREAD Thread = PsGetCurrentThread();
    PEPROCESS Process = PsGetCurrentProcess();
    NTSTATUS Status;
    PAGED_CODE();

    /* Validate the previous mode */
    if (KeGetPreviousMode() == KernelMode) return STATUS_INVALID_PARAMETER;

    Session = PsGetWin32Session();
    if (!Session)
        return STATUS_ACCESS_DENIED;

    /* Make sure it's not already win32 */
    if (Thread->Tcb.ServiceTable != KeServiceDescriptorTable)
    {
        /* We're already a win32 thread */
        return STATUS_ALREADY_WIN32;
    }

    /* Check if we don't already have a kernel-mode stack */
    if (!Thread->Tcb.LargeStack)
    {
        /* We don't create one */
        NewStack = (ULONG_PTR)MmCreateKernelStack(TRUE, 0);
        if (!NewStack)
        {
            /* Panic in user-mode */
            NtCurrentTeb()->LastErrorValue = ERROR_NOT_ENOUGH_MEMORY;
            return STATUS_NO_MEMORY;
        }

        /* We're about to switch stacks. Enter a guarded region */
        KeEnterGuardedRegion();

        /* Switch stacks */
        OldStack = KeSwitchKernelStack((PVOID)NewStack,
                                       (PVOID)(NewStack - KERNEL_STACK_SIZE));

        /* Leave the guarded region */
        KeLeaveGuardedRegion();

        /* Delete the old stack */
        MmDeleteKernelStack(OldStack, FALSE);
    }

    /* Always do the process callout! */
    Status = Session->Callouts.ProcessCallout(Process, TRUE);
    if (!NT_SUCCESS(Status)) return Status;

    /* Set the new service table */
    Thread->Tcb.ServiceTable = Session->ServiceTable;
    ASSERT(Thread->Tcb.Win32Thread == 0);

    /* Tell Win32k about our thread */
    Status = Session->Callouts.ThreadCallout(Thread, PsW32ThreadCalloutInitialize);
    if (!NT_SUCCESS(Status))
    {
        /* Revert our table */
        Thread->Tcb.ServiceTable = KeServiceDescriptorTable;
    }

    /* Return status */
    return Status;
}

VOID
NTAPI
KeGdiFlushUserBatch(VOID)
{
    PWIN32_SESSION Session = PsGetWin32Session();
    if (Session && Session->Callouts.BatchFlushRoutine)
        Session->Callouts.BatchFlushRoutine();
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 */
VOID
NTAPI
PsEstablishWin32Callouts(IN PWIN32_CALLOUTS_FPNS CalloutData)
{
    PWIN32_SESSION Session = MmGetWin32Session();

    if (!Session || !CalloutData->ProcessCallout || !CalloutData->ThreadCallout)
        return;

    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&KiServiceTableLock);

    if (Session->ServiceTable[WIN32K_SERVICE_INDEX].Base && !Session->Initialized)
    {
        Session->Callouts = *CalloutData;
        if (!PspWin32Registration.Initialized)
        {
            RtlCopyMemory(PspWin32Registration.ServiceTable, Session->ServiceTable,
                          sizeof(Session->ServiceTable));
            PspWin32Registration.Callouts = *CalloutData;
            WriteBooleanRelease(&PspWin32Registration.Initialized, TRUE);
        }

        /* Publish the service table and the callouts together. */
        WriteBooleanRelease(&Session->Initialized, TRUE);
    }

    ExReleasePushLockExclusive(&KiServiceTableLock);
    KeLeaveCriticalRegion();
}

/* EOF */
