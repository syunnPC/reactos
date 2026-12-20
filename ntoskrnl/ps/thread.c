/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ps/thread.c
 * PURPOSE:         Process Manager: Thread Management
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 *                  Thomas Weidenmueller (w3seek@reactos.org)
 */

/* INCLUDES ****************************************************************/

#include <ntoskrnl.h>
#include <userstack.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ******************************************************************/

extern BOOLEAN CcPfEnablePrefetcher;
extern ULONG MmReadClusterSize;
POBJECT_TYPE PsThreadType = NULL;

/* PRIVATE FUNCTIONS *********************************************************/

NTSTATUS
NTAPI
PspThreadOpen(
    _In_ OB_OPEN_REASON Reason,
    _In_ KPROCESSOR_MODE AccessMode,
    _In_opt_ PEPROCESS Process,
    _In_ PVOID ObjectBody,
    _Inout_ PACCESS_MASK GrantedAccess,
    _In_ ULONG HandleCount)
{
    if (*GrantedAccess & THREAD_SET_INFORMATION)
    {
        *GrantedAccess |= THREAD_SET_LIMITED_INFORMATION;
    }

    if (*GrantedAccess & THREAD_QUERY_INFORMATION)
    {
        *GrantedAccess |= THREAD_QUERY_LIMITED_INFORMATION;
    }

    return STATUS_SUCCESS;
}

VOID
NTAPI
PspUserThreadStartup(IN PKSTART_ROUTINE StartRoutine,
                     IN PVOID StartContext)
{
    PETHREAD Thread;
    PTEB Teb;
    BOOLEAN DeadThread = FALSE;
    KIRQL OldIrql;
    PAGED_CODE();
    PSTRACE(PS_THREAD_DEBUG,
            "StartRoutine: %p StartContext: %p\n", StartRoutine, StartContext);

    /* Go to Passive Level */
    KeLowerIrql(PASSIVE_LEVEL);
    Thread = PsGetCurrentThread();

    /* Check if the thread is dead */
    if (Thread->DeadThread)
    {
        /* Remember that we're dead */
        DeadThread = TRUE;
    }
    else
    {
        /* Get the Locale ID and save Preferred Proc */
        Teb =  NtCurrentTeb();
        Teb->CurrentLocale = MmGetSessionLocaleId();
        Teb->IdealProcessor = Thread->Tcb.IdealProcessor;
    }

    /* Check if this is a dead thread, or if we're hiding */
    if (!(Thread->DeadThread) && !(Thread->HideFromDebugger))
    {
        /* We're not, so notify the debugger */
        DbgkCreateThread(Thread, StartContext);
    }

    /* Make sure we're not already dead */
    if (!DeadThread)
    {
        /* Check if the Prefetcher is enabled */
        if (CcPfEnablePrefetcher)
        {
            /* FIXME: Prepare to prefetch this process */
        }

        /* Raise to APC */
        KeRaiseIrql(APC_LEVEL, &OldIrql);

        /* Queue the User APC */
        KiInitializeUserApc(KeGetExceptionFrame(&Thread->Tcb),
                            KeGetTrapFrame(&Thread->Tcb),
                            PspSystemDllEntryPoint,
                            NULL,
                            PspSystemDllBase,
                            NULL);

        /* Lower it back to passive */
        KeLowerIrql(PASSIVE_LEVEL);
    }
    else
    {
        /* We're dead, kill us now */
        PspTerminateThreadByPointer(Thread,
                                    STATUS_THREAD_IS_TERMINATING,
                                    TRUE);
    }

    /* Do we have a cookie set yet? */
    while (!SharedUserData->Cookie)
    {
        LARGE_INTEGER SystemTime;
        ULONG NewCookie;
        PKPRCB Prcb;

        /* Generate a new cookie */
        KeQuerySystemTime(&SystemTime);
        Prcb = KeGetCurrentPrcb();
        NewCookie = (Prcb->MmPageFaultCount ^ Prcb->InterruptTime ^
                    SystemTime.u.LowPart ^ SystemTime.u.HighPart ^
                    (ULONG)(ULONG_PTR)&SystemTime);

        /* Set the new cookie*/
        InterlockedCompareExchange((LONG*)&SharedUserData->Cookie,
                                   NewCookie,
                                   0);
    }
}

LONG
PspUnhandledExceptionInSystemThread(PEXCEPTION_POINTERS ExceptionPointers)
{
    /* Print debugging information */
    DPRINT1("PS: Unhandled Kernel Mode Exception Pointers = 0x%p\n",
            ExceptionPointers);
    DPRINT1("Code %x Addr %p Info0 %p Info1 %p Info2 %p Info3 %p\n",
            ExceptionPointers->ExceptionRecord->ExceptionCode,
            ExceptionPointers->ExceptionRecord->ExceptionAddress,
            ExceptionPointers->ExceptionRecord->ExceptionInformation[0],
            ExceptionPointers->ExceptionRecord->ExceptionInformation[1],
            ExceptionPointers->ExceptionRecord->ExceptionInformation[2],
            ExceptionPointers->ExceptionRecord->ExceptionInformation[3]);

    /* Bugcheck the system */
    KeBugCheckEx(SYSTEM_THREAD_EXCEPTION_NOT_HANDLED,
                 ExceptionPointers->ExceptionRecord->ExceptionCode,
                 (ULONG_PTR)ExceptionPointers->ExceptionRecord->ExceptionAddress,
                 (ULONG_PTR)ExceptionPointers->ExceptionRecord,
                 (ULONG_PTR)ExceptionPointers->ContextRecord);
    return 0;
}

VOID
NTAPI
PspSystemThreadStartup(IN PKSTART_ROUTINE StartRoutine,
                       IN PVOID StartContext)
{
    PETHREAD Thread;
    PSTRACE(PS_THREAD_DEBUG,
            "StartRoutine: %p StartContext: %p\n", StartRoutine, StartContext);

    /* Unlock the dispatcher Database */
    KeLowerIrql(PASSIVE_LEVEL);
    Thread = PsGetCurrentThread();

    /* Make sure the thread isn't gone */
    _SEH2_TRY
    {
        if (!(Thread->Terminated) && !(Thread->DeadThread))
        {
            /* Call the Start Routine */
            StartRoutine(StartContext);
        }
    }
    _SEH2_EXCEPT(PspUnhandledExceptionInSystemThread(_SEH2_GetExceptionInformation()))
    {
        /* Bugcheck if we got here */
        KeBugCheck(KMODE_EXCEPTION_NOT_HANDLED);
    }
    _SEH2_END;

    /* Exit the thread */
    PspTerminateThreadByPointer(Thread, STATUS_SUCCESS, TRUE);
}

typedef struct _PSP_USER_THREAD_INFO
{
    PVOID StartRoutine;
    PVOID Argument;
    ULONG Flags;
    SIZE_T ZeroBits;
    SIZE_T StackCommit;
    SIZE_T StackReserve;
    PVOID *TebAddress;
    PSIZE_T ClientIdLength;
    PSIZE_T TebAddressLength;
    KAFFINITY Affinity;
    UCHAR IdealProcessor;
} PSP_USER_THREAD_INFO, *PPSP_USER_THREAD_INFO;

/* Callers guard the entire capture, including attribute values, with SEH. */
NTSTATUS
NTAPI
PspCaptureAttributes(
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList,
    _In_ KPROCESSOR_MODE PreviousMode,
    _Out_writes_(PsAttributeMax) PPS_ATTRIBUTE Attributes)
{
    SIZE_T Length, Index;
    ULONG Number;
    PS_ATTRIBUTE Attribute;

    RtlZeroMemory(Attributes, sizeof(PS_ATTRIBUTE) * PsAttributeMax);
    if (!AttributeList)
        return STATUS_SUCCESS;

    if (PreviousMode != KernelMode)
        ProbeForRead(AttributeList, sizeof(SIZE_T), TYPE_ALIGNMENT(SIZE_T));

    Length = AttributeList->TotalLength;
    if (Length < sizeof(PS_ATTRIBUTE_LIST) || Length > FIELD_OFFSET(PS_ATTRIBUTE_LIST, Attributes[PsAttributeMax]) ||
        (Length - sizeof(SIZE_T)) % sizeof(PS_ATTRIBUTE))
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (PreviousMode != KernelMode)
        ProbeForRead(AttributeList, Length, TYPE_ALIGNMENT(PS_ATTRIBUTE_LIST));

    Length = (Length - sizeof(SIZE_T)) / sizeof(PS_ATTRIBUTE);
    for (Index = 0; Index < Length; Index++)
    {
        Attribute = AttributeList->Attributes[Index];
        Number = Attribute.Attribute & PS_ATTRIBUTE_NUMBER_MASK;
        if (Number >= PsAttributeMax || Attributes[Number].Size || !Attribute.Size)
            return STATUS_INVALID_PARAMETER;

        Attributes[Number] = Attribute;
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
PspInitializeUserContext(
    _In_ PEPROCESS Process,
    _In_ PPSP_USER_THREAD_INFO Info,
    _Out_ PINITIAL_TEB InitialTeb,
    _Out_ PCONTEXT Context)
{
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    SECTION_IMAGE_INFORMATION Image;
    SIZE_T StackCommit = Info->StackCommit;
    SIZE_T StackReserve = Info->StackReserve;
    SIZE_T ZeroBits = Info->ZeroBits;
    SIZE_T MinimumCommit;
    NTSTATUS Status;
#ifdef _M_IX86
    PVOID *Frame;
#elif defined(_M_IA64)
    PVOID Arguments[2];
#endif

    if (!Process->Peb || !Process->SectionObject)
        return STATUS_INVALID_PARAMETER;

    if (!StackCommit || !StackReserve)
    {
        Status = MmGetImageInformation(Process->SectionObject, &Image);
        if (!NT_SUCCESS(Status))
            return Status;
        if (!StackCommit)
            StackCommit = Image.CommittedStackSize;
        if (!StackReserve)
            StackReserve = Image.MaximumStackSize;
    }

    _SEH2_TRY
    {
        MinimumCommit = Process->Peb->MinimumStackCommit;
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        _SEH2_YIELD(return ExceptionCode);
    }
    _SEH2_END;

    /* The memory manager expects a native-width count of leading zeroes. */
    if (ZeroBits)
    {
#ifdef _WIN64
        if (ZeroBits < 32)
            ZeroBits += 32;
        else
            ZeroBits = 63 - RtlFindMostSignificantBit(ZeroBits);
#endif
        if (ZeroBits > MI_MAX_ZERO_BITS)
            return STATUS_INVALID_PARAMETER;
        if ((MAXULONG_PTR >> ZeroBits) >= (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS)
            ZeroBits = 0;
    }

    Status =
        RtlpAllocateUserStack(NtCurrentProcess(), StackReserve, max(MinimumCommit, StackCommit), ZeroBits, InitialTeb);
    if (!NT_SUCCESS(Status))
        return Status;

#ifdef _M_IA64
    Arguments[0] = Info->StartRoutine;
    Arguments[1] = Info->Argument;
    return RtlpInitializeUserContext(
        NtCurrentProcess(), Context, InitialTeb, PspUserThreadStart, Arguments, RTL_NUMBER_OF(Arguments));
#else
    RtlZeroMemory(Context, sizeof(*Context));
    Context->ContextFlags = CONTEXT_FULL;
#if defined(_M_IX86)
    Context->SegCs = KGDT_R3_CODE | RPL_MASK;
    Context->SegSs = Context->SegDs = Context->SegEs = KGDT_R3_DATA | RPL_MASK;
    Context->SegFs = KGDT_R3_TEB | RPL_MASK;
    Context->EFlags = EFLAGS_INTERRUPT_MASK;
    Context->Eip = (ULONG_PTR)PspUserThreadStart;
    Context->Eax = (ULONG_PTR)Info->StartRoutine;
    Context->Ebx = (ULONG_PTR)Info->Argument;
    Frame = (PVOID *)InitialTeb->StackBase - 3;
    Context->Esp = (ULONG_PTR)Frame;
    _SEH2_TRY
    {
        Frame[0] = NULL;
        Frame[1] = Info->StartRoutine;
        Frame[2] = Info->Argument;
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        Status = ExceptionCode;
    }
    _SEH2_END;
#elif defined(_M_AMD64)
    Context->Rip = (ULONG_PTR)PspUserThreadStart;
    /* KiInitializeContextThread reserves the return address and four home slots. */
    Context->Rsp = (ULONG_PTR)InitialTeb->StackBase;
    Context->Rcx = (ULONG_PTR)Info->StartRoutine;
    Context->Rdx = (ULONG_PTR)Info->Argument;
    Context->EFlags = EFLAGS_INTERRUPT_MASK;
    Context->MxCsr = Context->FltSave.MxCsr = INITIAL_MXCSR;
    Context->FltSave.ControlWord = INITIAL_FPCSR;
#elif defined(_M_ARM)
    Context->Pc = (ULONG_PTR)PspUserThreadStart & ~1UL;
    Context->Sp = (ULONG_PTR)InitialTeb->StackBase;
    Context->R0 = (ULONG_PTR)Info->StartRoutine;
    Context->R1 = (ULONG_PTR)Info->Argument;
    Context->Cpsr = CPSRM_USER;
    if ((ULONG_PTR)PspUserThreadStart & 1)
        Context->Cpsr |= CPSRC_THUMB;
#elif defined(_M_ARM64)
    Context->Pc = (ULONG_PTR)PspUserThreadStart;
    Context->Sp = (ULONG_PTR)InitialTeb->StackBase;
    Context->X0 = (ULONG_PTR)Info->StartRoutine;
    Context->X1 = (ULONG_PTR)Info->Argument;
#else
#error Unsupported user thread context
#endif
    return Status;
#endif
}

static
VOID
DECLSPEC_NOINLINE
PspReturnThreadInformation(
    _In_ PETHREAD Thread,
    _In_ HANDLE Handle,
    _Out_ PHANDLE ThreadHandle,
    _Out_opt_ PCLIENT_ID ClientId,
    _In_opt_ PPSP_USER_THREAD_INFO UserThread)
{
    if (ClientId)
        *ClientId = Thread->Cid;
    if (UserThread)
    {
        if (UserThread->TebAddress)
            *UserThread->TebAddress = Thread->Tcb.Teb;
        if (UserThread->ClientIdLength)
            *UserThread->ClientIdLength = sizeof(CLIENT_ID);
        if (UserThread->TebAddressLength)
            *UserThread->TebAddressLength = sizeof(PVOID);
    }
    *ThreadHandle = Handle;
}

static
NTSTATUS
NTAPI
PspCreateThread(OUT PHANDLE ThreadHandle,
                IN ACCESS_MASK DesiredAccess,
                IN POBJECT_ATTRIBUTES ObjectAttributes OPTIONAL,
                IN HANDLE ProcessHandle,
                IN PEPROCESS TargetProcess,
                OUT PCLIENT_ID ClientId,
                IN PCONTEXT ThreadContext,
                IN PINITIAL_TEB InitialTeb,
                IN BOOLEAN CreateSuspended,
                IN PKSTART_ROUTINE StartRoutine OPTIONAL,
                IN PVOID StartContext OPTIONAL,
                IN PPSP_USER_THREAD_INFO UserThread OPTIONAL)
{
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    HANDLE hThread;
    PEPROCESS Process;
    PETHREAD Thread;
    PTEB TebBase = NULL;
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    NTSTATUS Status, AccessStatus;
    HANDLE_TABLE_ENTRY CidEntry;
    ACCESS_STATE LocalAccessState;
    PACCESS_STATE AccessState = &LocalAccessState;
    AUX_ACCESS_DATA AuxData;
    BOOLEAN Result, SdAllocated;
    PSECURITY_DESCRIPTOR SecurityDescriptor;
    SECURITY_SUBJECT_CONTEXT SubjectContext;
    PAGED_CODE();
    PSTRACE(PS_THREAD_DEBUG,
            "ThreadContext: %p TargetProcess: %p ProcessHandle: %p\n",
            ThreadContext, TargetProcess, ProcessHandle);

    /* If we were called from PsCreateSystemThread, then we're kernel mode */
    if (StartRoutine) PreviousMode = KernelMode;

    /* Reference the Process by handle or pointer, depending on what we got */
    if (ProcessHandle)
    {
        /* Normal thread or System Thread */
        Status = ObReferenceObjectByHandle(ProcessHandle,
                                           PROCESS_CREATE_THREAD,
                                           PsProcessType,
                                           PreviousMode,
                                           (PVOID*)&Process,
                                           NULL);
        PSREFTRACE(Process);
    }
    else if (TargetProcess)
    {
        ObReferenceObject(TargetProcess);
        Process = TargetProcess;
        Status = STATUS_SUCCESS;
    }
    else
    {
        return STATUS_INVALID_HANDLE;
    }

    if (!NT_SUCCESS(Status)) return Status;

    /* Also make sure that User-Mode isn't trying to create a system thread */
    if ((PreviousMode != KernelMode) && (Process == PsInitialSystemProcess))
    {
        /* Fail */
        ObDereferenceObject(Process);
        return STATUS_INVALID_HANDLE;
    }

    /* Create Thread Object */
    Status = ObCreateObject(PreviousMode,
                            PsThreadType,
                            ObjectAttributes,
                            PreviousMode,
                            NULL,
                            sizeof(ETHREAD),
                            0,
                            0,
                            (PVOID*)&Thread);
    if (!NT_SUCCESS(Status))
    {
        /* We failed; dereference the process and exit */
        ObDereferenceObject(Process);
        return Status;
    }

    /* Zero the Object entirely */
    RtlZeroMemory(Thread, sizeof(ETHREAD));

    /* Initialize rundown protection */
    ExInitializeRundownProtection(&Thread->RundownProtect);

    /* Initialize exit code */
    Thread->ExitStatus = STATUS_PENDING;

    /* Set the Process CID */
    Thread->ThreadsProcess = Process;
    Thread->Cid.UniqueProcess = Process->UniqueProcessId;

    KeInitializeEvent(&Thread->AlertByThreadId, SynchronizationEvent, FALSE);

    /* Create Cid Handle */
    CidEntry.Object = Thread;
    CidEntry.GrantedAccess = 0;
    Thread->Cid.UniqueThread = ExCreateHandle(PspCidTable, &CidEntry);
    if (!Thread->Cid.UniqueThread)
    {
        /* We couldn't create the CID, dereference the thread and fail */
        ObDereferenceObject(Thread);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Save the read cluster size */
    Thread->ReadClusterSize = MmReadClusterSize;

    /* Initialize the LPC Reply Semaphore */
    KeInitializeSemaphore(&Thread->LpcReplySemaphore, 0, 1);

    /* Initialize the list heads and locks */
    InitializeListHead(&Thread->LpcReplyChain);
    InitializeListHead(&Thread->IrpList);
    InitializeListHead(&Thread->PostBlockList);
    InitializeListHead(&Thread->ActiveTimerListHead);
    KeInitializeSpinLock(&Thread->ActiveTimerListLock);

    /* Acquire rundown protection */
    if (!ExAcquireRundownProtection (&Process->RundownProtect))
    {
        /* Fail */
        ObDereferenceObject(Thread);
        return STATUS_PROCESS_IS_TERMINATING;
    }

    /* Now let the kernel initialize the context */
    if (ThreadContext)
    {
        if (UserThread)
        {
            KAPC_STATE ApcState;

            KeStackAttachProcess(&Process->Pcb, &ApcState);
            Status = PspInitializeUserContext(Process, UserThread, InitialTeb, ThreadContext);
            KeUnstackDetachProcess(&ApcState);
            if (!NT_SUCCESS(Status))
            {
                ExReleaseRundownProtection(&Process->RundownProtect);
                ObDereferenceObject(Thread);
                return Status;
            }

            if (UserThread->Flags & THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER)
                PspSetCrossThreadFlag(Thread, CT_HIDE_FROM_DEBUGGER_BIT);
        }

        Status = MmCreateTeb(Process, &Thread->Cid, InitialTeb, UserThread ? &UserThread->Flags : NULL, &TebBase);
        if (!NT_SUCCESS(Status))
        {
            /* Failed to create the TEB. Release rundown and dereference */
            ExReleaseRundownProtection(&Process->RundownProtect);
            ObDereferenceObject(Thread);
            return Status;
        }

        /* Set the Start Addresses from the untrusted ThreadContext */
        _SEH2_TRY
        {
            Thread->StartAddress = (PVOID)KeGetContextPc(ThreadContext);
            Thread->Win32StartAddress =
                UserThread ? UserThread->StartRoutine : (PVOID)KeGetContextReturnRegister(ThreadContext);
        }
        _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
        {
            Status = ExceptionCode;
        }
        _SEH2_END;

        /* Let the kernel initialize the thread */
        if (NT_SUCCESS(Status))
        {
            Status = KeInitThread(&Thread->Tcb,
                                  NULL,
                                  PspUserThreadStartup,
                                  NULL,
                                  Thread->StartAddress,
                                  ThreadContext,
                                  TebBase,
                                  &Process->Pcb);
        }
    }
    else
    {
        /* System Thread */
        Thread->StartAddress = StartRoutine;
        PspSetCrossThreadFlag(Thread, CT_SYSTEM_THREAD_BIT);

        /* Let the kernel initialize the thread */
        Status = KeInitThread(&Thread->Tcb,
                              NULL,
                              PspSystemThreadStartup,
                              StartRoutine,
                              StartContext,
                              NULL,
                              NULL,
                              &Process->Pcb);
    }

    /* Check if we failed */
    if (!NT_SUCCESS(Status))
    {
        /* Delete the TEB if we had done */
        if (TebBase) MmDeleteTeb(Process, TebBase);

        /* Release rundown and dereference */
        ExReleaseRundownProtection(&Process->RundownProtect);
        ObDereferenceObject(Thread);
        return Status;
    }

    /* Lock the process */
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Process->ProcessLock);

    Status = STATUS_PROCESS_IS_TERMINATING;

    /* Make sure the process didn't just die on us */
    if (Process->ProcessDelete) goto Quickie;

    /* Check if the thread was ours, terminated and it was user mode */
    if ((Thread->Terminated) &&
        (ThreadContext) &&
        (Thread->ThreadsProcess == Process))
    {
        /* Cleanup, we don't want to start it up and context switch */
        goto Quickie;
    }

    if (UserThread)
    {
        KAFFINITY Affinity = UserThread->Affinity ? UserThread->Affinity : Process->Pcb.Affinity;

        if ((Affinity & Process->Pcb.Affinity) != Affinity || (UserThread->IdealProcessor != MAXIMUM_PROCESSORS &&
                                                               !(Affinity & AFFINITY_MASK(UserThread->IdealProcessor))))
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Quickie;
        }
    }

    /*
     * Insert the Thread into the Process's Thread List
     * Note, this is the ETHREAD Thread List. It is removed in
     * ps/kill.c!PspExitThread.
     */
    InsertTailList(&Process->ThreadListHead, &Thread->ThreadListEntry);
    Process->ActiveThreads++;

    /* Start the thread */
    KeStartThread(&Thread->Tcb);
    if (UserThread)
    {
        if (UserThread->Affinity)
            KeSetAffinityThread(&Thread->Tcb, UserThread->Affinity);
        if (UserThread->IdealProcessor != MAXIMUM_PROCESSORS)
            KeSetIdealProcessorThread(&Thread->Tcb, UserThread->IdealProcessor);
    }

    /* Release the process lock */
    ExReleasePushLockExclusive(&Process->ProcessLock);
    KeLeaveCriticalRegion();

    /* Release rundown */
    ExReleaseRundownProtection(&Process->RundownProtect);

    /* Notify WMI */
    //WmiTraceProcess(Process, TRUE);
    //WmiTraceThread(Thread, InitialTeb, TRUE);

    /* Notify Thread Creation */
    PspRunCreateThreadNotifyRoutines(Thread, TRUE);

    /* Reference ourselves as a keep-alive */
    ObReferenceObjectEx(Thread, 2);

    /* Suspend the Thread if we have to */
    if (CreateSuspended) KeSuspendThread(&Thread->Tcb);

    /* Check if we were already terminated */
    if (Thread->Terminated) KeForceResumeThread(&Thread->Tcb);

    /* Create an access state */
    Status = SeCreateAccessStateEx(NULL,
                                   ThreadContext ?
                                   PsGetCurrentProcess() : Process,
                                   &LocalAccessState,
                                   &AuxData,
                                   DesiredAccess,
                                   &PsThreadType->TypeInfo.GenericMapping);
    if (!NT_SUCCESS(Status))
    {
        /* Access state failed, thread is dead */
        PspSetCrossThreadFlag(Thread, CT_DEAD_THREAD_BIT);

        /* If we were suspended, wake it up */
        if (CreateSuspended) KeResumeThread(&Thread->Tcb);

        /* Dispatch thread */
        KeReadyThread(&Thread->Tcb);

        /* Dereference completely to kill it */
        ObDereferenceObjectEx(Thread, 2);
        return Status;
    }

    /* Insert the Thread into the Object Manager */
    Status = ObInsertObject(Thread,
                            AccessState,
                            DesiredAccess,
                            0,
                            NULL,
                            &hThread);

    /* Delete the access state if we had one */
    if (AccessState) SeDeleteAccessState(AccessState);

    /* Check for success */
    if (NT_SUCCESS(Status))
    {
        /* Wrap in SEH to protect against bad user-mode pointers */
        _SEH2_TRY
        {
            PspReturnThreadInformation(Thread, hThread, ThreadHandle, ClientId, UserThread);
        }
        _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
        {
            /* Thread insertion failed, thread is dead */
            PspSetCrossThreadFlag(Thread, CT_DEAD_THREAD_BIT);

            /* If we were suspended, wake it up */
            if (CreateSuspended) KeResumeThread(&Thread->Tcb);

            /* Dispatch thread */
            KeReadyThread(&Thread->Tcb);

            /* Dereference it, leaving only the keep-alive */
            ObDereferenceObject(Thread);

            /* Close its handle, killing it */
            ObCloseHandle(hThread, PreviousMode);

            /* Return the exception code */
            _SEH2_YIELD(return ExceptionCode);
        }
        _SEH2_END;
    }
    else
    {
        /* Thread insertion failed, thread is dead */
        PspSetCrossThreadFlag(Thread, CT_DEAD_THREAD_BIT);

        /* If we were suspended, wake it up */
        if (CreateSuspended) KeResumeThread(&Thread->Tcb);
    }

    /* Get the create time */
    KeQuerySystemTime(&Thread->CreateTime);
    ASSERT(!(Thread->CreateTime.HighPart & 0xF0000000));

    /* Make sure the thread isn't dead */
    if (!Thread->DeadThread)
    {
        /* Get the thread's SD */
        Status = ObGetObjectSecurity(Thread,
                                     &SecurityDescriptor,
                                     &SdAllocated);
        if (!NT_SUCCESS(Status))
        {
            /* Thread insertion failed, thread is dead */
            PspSetCrossThreadFlag(Thread, CT_DEAD_THREAD_BIT);

            /* If we were suspended, wake it up */
            if (CreateSuspended) KeResumeThread(&Thread->Tcb);

            /* Dispatch thread */
            KeReadyThread(&Thread->Tcb);

            /* Dereference it, leaving only the keep-alive */
            ObDereferenceObject(Thread);

            /* Close its handle, killing it */
            ObCloseHandle(hThread, PreviousMode);
            return Status;
        }

        /* Create the subject context */
        SubjectContext.ProcessAuditId = Process;
        SubjectContext.PrimaryToken = PsReferencePrimaryToken(Process);
        SubjectContext.ClientToken = NULL;

        /* Do the access check */
        Result = SeAccessCheck(SecurityDescriptor,
                               &SubjectContext,
                               FALSE,
                               MAXIMUM_ALLOWED,
                               0,
                               NULL,
                               &PsThreadType->TypeInfo.GenericMapping,
                               PreviousMode,
                               &Thread->GrantedAccess,
                               &AccessStatus);

        /* Dereference the token and let go the SD */
        ObFastDereferenceObject(&Process->Token,
                                SubjectContext.PrimaryToken);
        ObReleaseObjectSecurity(SecurityDescriptor, SdAllocated);

        /* Remove access if it failed */
        if (!Result) Thread->GrantedAccess = 0;

        /* Set at least some minimum access */
        Thread->GrantedAccess |= (THREAD_TERMINATE |
                                  THREAD_SET_INFORMATION |
                                  THREAD_QUERY_INFORMATION |
                                  THREAD_QUERY_LIMITED_INFORMATION);
    }
    else
    {
        /* Set the thread access mask to maximum */
        Thread->GrantedAccess = THREAD_ALL_ACCESS;
    }

    /* Dispatch thread */
    KeReadyThread(&Thread->Tcb);

    /* Dereference it, leaving only the keep-alive */
    ObDereferenceObject(Thread);

    /* Return */
    return Status;

    /* Most annoying failure case ever, where we undo almost all manually */
Quickie:
    /* When we get here, the process is locked, unlock it */
    ExReleasePushLockExclusive(&Process->ProcessLock);
    KeLeaveCriticalRegion();

    /* Uninitialize it */
    KeUninitThread(&Thread->Tcb);

    /* If we had a TEB, delete it */
    if (TebBase) MmDeleteTeb(Process, TebBase);

    /* Release rundown protection, which we also hold */
    ExReleaseRundownProtection(&Process->RundownProtect);

    /* Dereference the thread and return failure */
    ObDereferenceObject(Thread);
    return Status;
}

static
NTSTATUS
PspCreateUserThreadInternal(
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK DesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ThreadAttributes,
    _In_ PEPROCESS Process,
    _Out_opt_ PCLIENT_ID ClientId,
    _In_ PPSP_USER_THREAD_INFO Info)
{
    INITIAL_TEB InitialTeb = {0};
    CONTEXT Context;
    KAPC_STATE ApcState;
    NTSTATUS Status;

    Status = PspCreateThread(
        ThreadHandle, DesiredAccess, ThreadAttributes, NULL, Process, ClientId, &Context, &InitialTeb,
        !!(Info->Flags & THREAD_CREATE_FLAGS_CREATE_SUSPENDED), NULL, NULL, Info);
    if (!NT_SUCCESS(Status) && InitialTeb.AllocatedStackBase && ExAcquireRundownProtection(&Process->RundownProtect))
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        RtlpFreeUserStack(NtCurrentProcess(), &InitialTeb);
        KeUnstackDetachProcess(&ApcState);
        ExReleaseRundownProtection(&Process->RundownProtect);
    }

    return Status;
}

NTSTATUS
NTAPI
PspCreateUserThread(
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK DesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ThreadAttributes,
    _In_ PEPROCESS Process,
    _In_ PVOID StartRoutine,
    _In_opt_ PVOID Argument,
    _In_ ULONG Flags,
    _In_ SIZE_T ZeroBits,
    _In_ SIZE_T StackCommit,
    _In_ SIZE_T StackReserve,
    _Out_opt_ PCLIENT_ID ClientId,
    _Out_opt_ PVOID *TebAddress,
    _In_ KAFFINITY Affinity,
    _In_ UCHAR IdealProcessor)
{
    PSP_USER_THREAD_INFO Info = {0};

    Info.StartRoutine = StartRoutine;
    Info.Argument = Argument;
    Info.Flags = Flags;
    Info.ZeroBits = ZeroBits;
    Info.StackCommit = StackCommit;
    Info.StackReserve = StackReserve;
    Info.TebAddress = TebAddress;
    Info.Affinity = Affinity;
    Info.IdealProcessor = IdealProcessor;
    return PspCreateUserThreadInternal(ThreadHandle, DesiredAccess, ThreadAttributes, Process, ClientId, &Info);
}

static
NTSTATUS
DECLSPEC_NOINLINE
PspCaptureThreadParameters(
    _Out_ PHANDLE ThreadHandle,
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList,
    _In_ KPROCESSOR_MODE PreviousMode,
    _Inout_ PPSP_USER_THREAD_INFO Info,
    _Out_ PCLIENT_ID *ClientId)
{
    PS_ATTRIBUTE Attributes[PsAttributeMax];
    PPS_ATTRIBUTE Attribute;
    PROCESSOR_NUMBER Processor;
    GROUP_AFFINITY Affinity;
    ULONG Index;
    NTSTATUS Status;

    if (PreviousMode != KernelMode)
        ProbeForWrite(ThreadHandle, sizeof(*ThreadHandle), 1);

    *ClientId = NULL;
    if (!AttributeList)
        return STATUS_SUCCESS;

    Status = PspCaptureAttributes(AttributeList, PreviousMode, Attributes);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Index = 0; Index < PsAttributeMax; Index++)
    {
        Attribute = &Attributes[Index];
        if (!Attribute->Size)
            continue;

        switch (Attribute->Attribute)
        {
            case PS_ATTRIBUTE_CLIENT_ID:
                if (Attribute->Size != sizeof(CLIENT_ID))
                    return STATUS_INVALID_PARAMETER;
                *ClientId = Attribute->ValuePtr;
                Info->ClientIdLength = Attribute->ReturnLength;
                break;

            case PS_ATTRIBUTE_TEB_ADDRESS:
                if (Attribute->Size != sizeof(PVOID))
                    return STATUS_INVALID_PARAMETER;
                Info->TebAddress = Attribute->ValuePtr;
                Info->TebAddressLength = Attribute->ReturnLength;
                break;

            case PS_ATTRIBUTE_GROUP_AFFINITY:
                if (Attribute->Size != sizeof(Affinity))
                    return STATUS_INVALID_PARAMETER;
                if (PreviousMode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, sizeof(Affinity), TYPE_ALIGNMENT(GROUP_AFFINITY));
                Affinity = *(PGROUP_AFFINITY)Attribute->ValuePtr;
                if (Affinity.Group || !Affinity.Mask)
                    return STATUS_INVALID_PARAMETER;
                Info->Affinity = Affinity.Mask;
                continue;

            case PS_ATTRIBUTE_IDEAL_PROCESSOR:
                if (Attribute->Size != sizeof(Processor))
                    return STATUS_INVALID_PARAMETER;
                if (PreviousMode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, sizeof(Processor), TYPE_ALIGNMENT(PROCESSOR_NUMBER));
                Processor = *(PPROCESSOR_NUMBER)Attribute->ValuePtr;
                if (Processor.Group || Processor.Number >= KeNumberProcessors)
                    return STATUS_INVALID_PARAMETER;
                Info->IdealProcessor = Processor.Number;
                continue;

            default:
                return STATUS_INVALID_PARAMETER;
        }

        if (PreviousMode != KernelMode)
        {
            ProbeForWrite(Attribute->ValuePtr, Attribute->Size, TYPE_ALIGNMENT(PVOID));
            if (Attribute->ReturnLength)
                ProbeForWrite(Attribute->ReturnLength, sizeof(SIZE_T), 1);
        }
    }

    return STATUS_SUCCESS;
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
NtCreateThreadEx(
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK DesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_ HANDLE ProcessHandle,
    _In_ PUSER_THREAD_START_ROUTINE StartRoutine,
    _In_opt_ PVOID Argument,
    _In_ ULONG CreateFlags,
    _In_ SIZE_T ZeroBits,
    _In_ SIZE_T StackSize,
    _In_ SIZE_T MaximumStackSize,
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList)
{
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PSP_USER_THREAD_INFO Info = {0};
    PCLIENT_ID ClientId;
    PEPROCESS Process;
    NTSTATUS Status;
    PAGED_CODE();

    if (CreateFlags & ~(THREAD_CREATE_FLAGS_CREATE_SUSPENDED | THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH |
                        THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Info.StartRoutine = StartRoutine;
    Info.Argument = Argument;
    Info.Flags = CreateFlags;
    Info.ZeroBits = ZeroBits;
    Info.StackCommit = StackSize;
    Info.StackReserve = MaximumStackSize;
    Info.IdealProcessor = MAXIMUM_PROCESSORS;

    _SEH2_TRY
    {
        Status = PspCaptureThreadParameters(ThreadHandle, AttributeList, PreviousMode, &Info, &ClientId);
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        _SEH2_YIELD(return ExceptionCode);
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ObReferenceObjectByHandle(
        ProcessHandle, PROCESS_CREATE_THREAD, PsProcessType, PreviousMode, (PVOID *)&Process, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = PspCreateUserThreadInternal(ThreadHandle, DesiredAccess, ObjectAttributes, Process, ClientId, &Info);
    ObDereferenceObject(Process);
    return Status;
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 */
NTSTATUS
NTAPI
PsCreateSystemThread(OUT PHANDLE ThreadHandle,
                     IN ACCESS_MASK DesiredAccess,
                     IN POBJECT_ATTRIBUTES ObjectAttributes,
                     IN HANDLE ProcessHandle,
                     IN PCLIENT_ID ClientId,
                     IN PKSTART_ROUTINE StartRoutine,
                     IN PVOID StartContext)
{
    PEPROCESS TargetProcess = NULL;
    HANDLE Handle = ProcessHandle;
    PAGED_CODE();
    PSTRACE(PS_THREAD_DEBUG,
            "ProcessHandle: %p StartRoutine: %p StartContext: %p\n",
            ProcessHandle, StartRoutine, StartContext);

    /* Check if we have a handle. If not, use the System Process */
    if (!ProcessHandle)
    {
        Handle = NULL;
        TargetProcess = PsInitialSystemProcess;
    }

    /* Call the shared function */
    return PspCreateThread(ThreadHandle,
                           DesiredAccess,
                           ObjectAttributes,
                           Handle,
                           TargetProcess,
                           ClientId,
                           NULL,
                           NULL,
                           FALSE,
                           StartRoutine,
                           StartContext,
                           NULL);
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
PsLookupThreadByThreadId(IN HANDLE ThreadId,
                         OUT PETHREAD *Thread)
{
    PHANDLE_TABLE_ENTRY CidEntry;
    PETHREAD FoundThread;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    PAGED_CODE();
    PSTRACE(PS_THREAD_DEBUG, "ThreadId: %p\n", ThreadId);
    KeEnterCriticalRegion();

    /* Get the CID Handle Entry */
    CidEntry = ExMapHandleToPointer(PspCidTable, ThreadId);
    if (CidEntry)
    {
        /* Get the Thread */
        FoundThread = CidEntry->Object;

        /* Make sure it's really a thread */
        if (FoundThread->Tcb.Header.Type == ThreadObject)
        {
            /* Safe Reference and return it */
            if (ObReferenceObjectSafe(FoundThread))
            {
                *Thread = FoundThread;
                Status = STATUS_SUCCESS;
            }
        }

        /* Unlock the Entry */
        ExUnlockHandleTableEntry(PspCidTable, CidEntry);
    }

    /* Return to caller */
    KeLeaveCriticalRegion();
    return Status;
}

/*
 * @implemented
 */
ULONG
NTAPI
PsGetThreadFreezeCount(IN PETHREAD Thread)
{
    return Thread->Tcb.FreezeCount;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
PsGetThreadHardErrorsAreDisabled(IN PETHREAD Thread)
{
    return Thread->HardErrorsAreDisabled ? TRUE : FALSE;
}

/*
 * @implemented
 */
HANDLE
NTAPI
PsGetThreadId(IN PETHREAD Thread)
{
    return Thread->Cid.UniqueThread;
}

/*
 * @implemented
 */
HANDLE
NTAPI
PsGetCurrentThreadId(VOID)
{
    return PsGetCurrentThread()->Cid.UniqueThread;
}

/*
 * @implemented
 */
PEPROCESS
NTAPI
PsGetThreadProcess(IN PETHREAD Thread)
{
    return Thread->ThreadsProcess;
}

/*
 * @implemented
 */
PEPROCESS
NTAPI
PsGetCurrentThreadProcess(VOID)
{
    return PsGetCurrentThread()->ThreadsProcess;
}

/*
 * @implemented
 */
HANDLE
NTAPI
PsGetThreadProcessId(IN PETHREAD Thread)
{
    return Thread->Cid.UniqueProcess;
}

/*
 * @implemented
 */
HANDLE
NTAPI
PsGetCurrentThreadProcessId(VOID)
{
    return PsGetCurrentThread()->Cid.UniqueProcess;
}

/*
 * @implemented
 */
ULONG
NTAPI
PsGetThreadSessionId(IN PETHREAD Thread)
{
    return MmGetSessionId(Thread->ThreadsProcess);
}

/*
 * @implemented
 */
PTEB
NTAPI
PsGetThreadTeb(IN PETHREAD Thread)
{
    return Thread->Tcb.Teb;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsGetCurrentThreadTeb(VOID)
{
    return PsGetCurrentThread()->Tcb.Teb;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsGetThreadWin32Thread(IN PETHREAD Thread)
{
    return Thread->Tcb.Win32Thread;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsGetCurrentThreadWin32Thread(VOID)
{
    return PsGetCurrentThread()->Tcb.Win32Thread;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsGetCurrentThreadWin32ThreadAndEnterCriticalRegion(
    _Out_ HANDLE* OutProcessId)
{
    PETHREAD CurrentThread;

    /* Get the current thread */
    CurrentThread = PsGetCurrentThread();

    /* Return the process id */
    *OutProcessId = CurrentThread->Cid.UniqueProcess;

    /* Enter critical region */
    KeEnterCriticalRegion();

    /* Return the win32 thread */
    return CurrentThread->Tcb.Win32Thread;
}

/*
 * @implemented
 */
KPROCESSOR_MODE
NTAPI
PsGetCurrentThreadPreviousMode(VOID)
{
    return (KPROCESSOR_MODE)PsGetCurrentThread()->Tcb.PreviousMode;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsGetCurrentThreadStackBase(VOID)
{
    return PsGetCurrentThread()->Tcb.StackBase;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsGetCurrentThreadStackLimit(VOID)
{
    return (PVOID)PsGetCurrentThread()->Tcb.StackLimit;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
PsIsThreadTerminating(IN PETHREAD Thread)
{
    return Thread->Terminated ? TRUE : FALSE;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
PsIsSystemThread(IN PETHREAD Thread)
{
    return Thread->SystemThread ? TRUE: FALSE;
}

/*
 * @implemented
 */
BOOLEAN
NTAPI
PsIsThreadImpersonating(IN PETHREAD Thread)
{
    return Thread->ActiveImpersonationInfo ? TRUE : FALSE;
}

/*
 * @implemented
 */
VOID
NTAPI
PsSetThreadHardErrorsAreDisabled(IN PETHREAD Thread,
                                 IN BOOLEAN HardErrorsAreDisabled)
{
    Thread->HardErrorsAreDisabled = HardErrorsAreDisabled;
}

/*
 * @implemented
 */
PVOID
NTAPI
PsSetThreadWin32Thread(
    _Inout_ PETHREAD Thread,
    _In_ PVOID Win32Thread,
    _In_ PVOID OldWin32Thread)
{
    /* Are we setting the win32 process? */
    if (Win32Thread != NULL)
    {
        /* Just exchange it */
        return InterlockedExchangePointer(&Thread->Tcb.Win32Thread,
                                          Win32Thread);
    }
    else
    {
        /* We are resetting, only exchange when the old win32 thread matches */
        return InterlockedCompareExchangePointer(&Thread->Tcb.Win32Thread,
                                                 Win32Thread,
                                                 OldWin32Thread);
    }
}

NTSTATUS
NTAPI
PsWrapApcWow64Thread(IN OUT PVOID *ApcContext,
                     IN OUT PVOID *ApcRoutine)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
NtCreateThread(OUT PHANDLE ThreadHandle,
               IN ACCESS_MASK DesiredAccess,
               IN POBJECT_ATTRIBUTES ObjectAttributes OPTIONAL,
               IN HANDLE ProcessHandle,
               OUT PCLIENT_ID ClientId,
               IN PCONTEXT ThreadContext,
               IN PINITIAL_TEB InitialTeb,
               IN BOOLEAN CreateSuspended)
{
    INITIAL_TEB SafeInitialTeb;
    PAGED_CODE();
    PSTRACE(PS_THREAD_DEBUG,
            "ProcessHandle: %p Context: %p\n", ProcessHandle, ThreadContext);

    /* Check if this was from user-mode */
    if (KeGetPreviousMode() != KernelMode)
    {
        /* Make sure that we got a context */
        if (!ThreadContext) return STATUS_INVALID_PARAMETER;

        /* Protect checks */
        _SEH2_TRY
        {
            /* Make sure the handle pointer we got is valid */
            ProbeForWriteHandle(ThreadHandle);

            /* Check if the caller wants a client id */
            if (ClientId)
            {
                /* Make sure we can write to it */
                ProbeForWrite(ClientId, sizeof(CLIENT_ID), sizeof(ULONG));
            }

            /* Make sure that the entire context is readable */
            ProbeForRead(ThreadContext, sizeof(CONTEXT), sizeof(ULONG));

            /* Check the Initial TEB */
            ProbeForRead(InitialTeb, sizeof(INITIAL_TEB), sizeof(ULONG));
            SafeInitialTeb = *InitialTeb;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* Return the exception code */
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }
    else
    {
        /* Use the Initial TEB as is */
        SafeInitialTeb = *InitialTeb;
    }

    /* Call the shared function */
    return PspCreateThread(ThreadHandle,
                           DesiredAccess,
                           ObjectAttributes,
                           ProcessHandle,
                           NULL,
                           ClientId,
                           ThreadContext,
                           &SafeInitialTeb,
                           CreateSuspended,
                           NULL,
                           NULL,
                           NULL);
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
NtOpenThread(OUT PHANDLE ThreadHandle,
             IN ACCESS_MASK DesiredAccess,
             IN POBJECT_ATTRIBUTES ObjectAttributes,
             IN PCLIENT_ID ClientId OPTIONAL)
{
    KPROCESSOR_MODE PreviousMode = KeGetPreviousMode();
    CLIENT_ID SafeClientId;
    ULONG Attributes = 0;
    HANDLE hThread = NULL;
    NTSTATUS Status;
    PETHREAD Thread;
    BOOLEAN HasObjectName = FALSE;
    ACCESS_STATE AccessState;
    AUX_ACCESS_DATA AuxData;
    PAGED_CODE();
    PSTRACE(PS_THREAD_DEBUG,
            "ClientId: %p ObjectAttributes: %p\n", ClientId, ObjectAttributes);

    /* Check if we were called from user mode */
    if (PreviousMode != KernelMode)
    {
        /* Enter SEH for probing */
        _SEH2_TRY
        {
            /* Probe the thread handle */
            ProbeForWriteHandle(ThreadHandle);

            /* Check for a CID structure */
            if (ClientId)
            {
                /* Probe and capture it */
                ProbeForRead(ClientId, sizeof(CLIENT_ID), sizeof(ULONG));
                SafeClientId = *ClientId;
                ClientId = &SafeClientId;
            }

            /*
             * Just probe the object attributes structure, don't capture it
             * completely. This is done later if necessary
             */
            ProbeForRead(ObjectAttributes,
                         sizeof(OBJECT_ATTRIBUTES),
                         sizeof(ULONG));
            HasObjectName = (ObjectAttributes->ObjectName != NULL);

            /* Validate user attributes */
            Attributes = ObpValidateAttributes(ObjectAttributes->Attributes, PreviousMode);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* Return the exception code */
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }
    else
    {
        /* Otherwise just get the data directly */
        HasObjectName = (ObjectAttributes->ObjectName != NULL);

        /* Still have to sanitize attributes */
        Attributes = ObpValidateAttributes(ObjectAttributes->Attributes, PreviousMode);
    }

    /* Can't pass both, fail */
    if ((HasObjectName) && (ClientId)) return STATUS_INVALID_PARAMETER_MIX;

    /* Create an access state */
    Status = SeCreateAccessState(&AccessState,
                                 &AuxData,
                                 DesiredAccess,
                                 &PsThreadType->TypeInfo.GenericMapping);
    if (!NT_SUCCESS(Status)) return Status;

    /* Check if this is a debugger */
    if (SeSinglePrivilegeCheck(SeDebugPrivilege, PreviousMode))
    {
        /* Did he want full access? */
        if (AccessState.RemainingDesiredAccess & MAXIMUM_ALLOWED)
        {
            /* Give it to him */
            AccessState.PreviouslyGrantedAccess |= THREAD_ALL_ACCESS;
        }
        else
        {
            /* Otherwise just give every other access he could want */
            AccessState.PreviouslyGrantedAccess |=
                AccessState.RemainingDesiredAccess;
        }

        /* The caller desires nothing else now */
        AccessState.RemainingDesiredAccess = 0;
    }

    /* Open by name if one was given */
    if (HasObjectName)
    {
        /* Open it */
        Status = ObOpenObjectByName(ObjectAttributes,
                                    PsThreadType,
                                    PreviousMode,
                                    &AccessState,
                                    0,
                                    NULL,
                                    &hThread);

        /* Get rid of the access state */
        SeDeleteAccessState(&AccessState);
    }
    else if (ClientId)
    {
        /* Open by Thread ID */
        if (ClientId->UniqueProcess)
        {
            /* Get the Process */
            Status = PsLookupProcessThreadByCid(ClientId, NULL, &Thread);
        }
        else
        {
            /* Get the Process */
            Status = PsLookupThreadByThreadId(ClientId->UniqueThread, &Thread);
        }

        /* Check if we didn't find anything */
        if (!NT_SUCCESS(Status))
        {
            /* Get rid of the access state and return */
            SeDeleteAccessState(&AccessState);
            return Status;
        }

        /* Open the Thread Object */
        Status = ObOpenObjectByPointer(Thread,
                                       Attributes,
                                       &AccessState,
                                       0,
                                       PsThreadType,
                                       PreviousMode,
                                       &hThread);

        /* Delete the access state and dereference the thread */
        SeDeleteAccessState(&AccessState);
        ObDereferenceObject(Thread);
    }
    else
    {
        /* Neither an object name nor a client id was passed */
        return STATUS_INVALID_PARAMETER_MIX;
    }

    /* Check for success */
    if (NT_SUCCESS(Status))
    {
        /* Protect against bad user-mode pointers */
        _SEH2_TRY
        {
            /* Write back the handle */
            *ThreadHandle = hThread;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* Get the exception code */
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    /* Return status */
    return Status;
}

NTSTATUS
NTAPI
NtWaitForAlertByThreadId(
    _In_opt_ PVOID AddressHint,
    _In_opt_ PLARGE_INTEGER Timeout)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    LARGE_INTEGER CapturedTimeout;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(AddressHint);
    PAGED_CODE();

    if (Timeout && PreviousMode != KernelMode)
    {
        _SEH2_TRY
        {
#if defined(_M_ARM64) || defined(_M_IA64)
            ProbeForRead(Timeout, sizeof(*Timeout), TYPE_ALIGNMENT(LARGE_INTEGER));
#endif
            CapturedTimeout = ProbeForReadLargeInteger(Timeout);
            Timeout = &CapturedTimeout;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    /* A synchronization event coalesces alerts and consumes one atomically. */
    Status = KeWaitForSingleObject(&PsGetCurrentThread()->AlertByThreadId,
                                   UserRequest,
                                   PreviousMode,
                                   FALSE,
                                   Timeout);
    return Status == STATUS_SUCCESS ? STATUS_ALERTED : Status;
}

NTSTATUS
NTAPI
NtAlertThreadByThreadId(_In_ HANDLE ThreadId)
{
    PETHREAD Thread;
    NTSTATUS Status;

    PAGED_CODE();

    if (!ThreadId || !NT_SUCCESS(PsLookupThreadByThreadId(ThreadId, &Thread)))
        return STATUS_INVALID_CID;

    if (Thread->Cid.UniqueThread != ThreadId)
        Status = STATUS_INVALID_CID;
    else if (Thread->ThreadsProcess != PsGetCurrentThread()->ThreadsProcess)
        Status = STATUS_ACCESS_DENIED;
    else
    {
        KeSetEvent(&Thread->AlertByThreadId, IO_NO_INCREMENT, FALSE);
        Status = STATUS_SUCCESS;
    }

    ObDereferenceObject(Thread);
    return Status;
}

NTSTATUS
NTAPI
NtAlertMultipleThreadByThreadId(
    _In_reads_(Count) PHANDLE MultipleThreadId,
    _In_ ULONG Count,
    _In_opt_ PVOID Reserved,
    _In_ ULONG Flags)
{
    HANDLE ThreadIds[MAXIMUM_WAIT_OBJECTS];
    NTSTATUS Status, Result = STATUS_SUCCESS;
    ULONG i;

    PAGED_CODE();

    if (Reserved || Flags || !Count || Count > RTL_NUMBER_OF(ThreadIds))
        return STATUS_INVALID_PARAMETER;

    _SEH2_TRY
    {
        if (ExGetPreviousMode() != KernelMode)
            ProbeForRead(MultipleThreadId, Count * sizeof(HANDLE), TYPE_ALIGNMENT(HANDLE));
        RtlCopyMemory(ThreadIds, MultipleThreadId, Count * sizeof(HANDLE));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    for (i = 0; i < Count; ++i)
    {
        Status = NtAlertThreadByThreadId(ThreadIds[i]);
        if (!NT_SUCCESS(Status) && NT_SUCCESS(Result))
            Result = Status;
    }
    return Result;
}

/* EOF */
