/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Cloning the current process and calling thread
 */

#include <rtl.h>
#include <heap.h>

extern RTL_CRITICAL_SECTION RtlCriticalSectionLock;
extern RTL_CRITICAL_SECTION RtlpVectoredHandlerLock;
extern PRTLP_CURDIR_REF RtlpCurDirRef;

#ifdef _M_IX86
VOID NTAPI
RtlpCaptureCloneContext(PCONTEXT Context);
#endif

typedef struct _RTL_CLONE_FRAME
{
    TEB_ACTIVE_FRAME Frame;
    ULONG Flags;
    LCID Locale;
    volatile BOOLEAN Cloned;
    CONTEXT Context;
} RTL_CLONE_FRAME, *PRTL_CLONE_FRAME;

static const TEB_ACTIVE_FRAME_CONTEXT RtlpCloneFrameContext = {0, "RtlCloneUserProcess"};

static VOID
RtlpAcquireProcessLocks(VOID)
{
    PPEB Peb = NtCurrentPeb();
    ULONG i;

    RtlEnterCriticalSection(Peb->LoaderLock);
    RtlAcquirePebLock();
    RtlEnterCriticalSection(&RtlpVectoredHandlerLock);
    RtlEnterCriticalSection(&RtlpProcessHeapsListLock);
    for (i = 0; i < Peb->NumberOfHeaps; ++i)
        RtlLockHeap(Peb->ProcessHeaps[i]);
    RtlEnterCriticalSection(&RtlCriticalSectionLock);
}

static VOID
RtlpReleaseProcessLock(PRTL_CRITICAL_SECTION Lock, BOOLEAN Cloned)
{
    if (Cloned)
    {
        /* Only the calling thread survives. Keep its recursive acquisitions. */
        Lock->OwningThread = NtCurrentTeb()->ClientId.UniqueThread;
        Lock->LockCount = Lock->RecursionCount - 1;
        Lock->LockSemaphore = NULL;
    }
    RtlLeaveCriticalSection(Lock);
}

static VOID
RtlpReleaseProcessLocks(BOOLEAN Cloned)
{
    PPEB Peb = NtCurrentPeb();
    PHEAP Heap;
    ULONG i;

    RtlpReleaseProcessLock(&RtlCriticalSectionLock, Cloned);
    for (i = Peb->NumberOfHeaps; i != 0; --i)
    {
        Heap = Peb->ProcessHeaps[i - 1];
        if (!(Heap->Flags & HEAP_NO_SERIALIZE))
            RtlpReleaseProcessLock(&Heap->LockVariable->CriticalSection, Cloned);
    }
    RtlpReleaseProcessLock(&RtlpProcessHeapsListLock, Cloned);
    RtlpReleaseProcessLock(&RtlpVectoredHandlerLock, Cloned);
    RtlpReleaseProcessLock(Peb->FastPebLock, Cloned);
    RtlpReleaseProcessLock(Peb->LoaderLock, Cloned);
}

BOOLEAN
NTAPI
RtlpCompleteProcessClone(PCONTEXT Context)
{
    PTEB_ACTIVE_FRAME Frame = RtlGetFrame();
    PRTL_CLONE_FRAME Clone;

    if (!Frame || Frame->Context != &RtlpCloneFrameContext)
        return FALSE;

    Clone = CONTAINING_RECORD(Frame, RTL_CLONE_FRAME, Frame);
    RtlPopFrame(Frame);
    if (!(Clone->Flags & RTL_CLONE_PROCESS_FLAGS_NO_SYNCHRONIZE))
        RtlpReleaseProcessLocks(TRUE);

    if (!(Clone->Flags & RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES))
    {
        NtCurrentPeb()->ProcessParameters->CurrentDirectory.Handle = NULL;
        if (RtlpCurDirRef)
            RtlpCurDirRef->Handle = NULL;
    }

    /* The startup APC resumes the saved call frame, including its original SP. */
    NtCurrentTeb()->CurrentLocale = Clone->Locale;
    *Context = Clone->Context;
    Clone->Cloned = TRUE;
    return TRUE;
}

/*
 * @implemented
 */
NTSTATUS
NTAPI
RtlCloneUserProcess(
    _In_ ULONG ProcessFlags,
    _In_opt_ PSECURITY_DESCRIPTOR ProcessSecurityDescriptor,
    _In_opt_ PSECURITY_DESCRIPTOR ThreadSecurityDescriptor,
    _In_opt_ HANDLE DebugPort,
    _Out_ PRTL_USER_PROCESS_INFORMATION ProcessInformation)
{
    RTL_CLONE_FRAME Clone = {0};
    RTL_USER_PROCESS_INFORMATION Info = {0};
    INITIAL_TEB InitialTeb = {0};
    OBJECT_ATTRIBUTES Attributes;
    PTEB Teb = NtCurrentTeb();
    ULONG Flags = 0;
    NTSTATUS Status;

    if (ProcessFlags & ~(RTL_CLONE_PROCESS_FLAGS_CREATE_SUSPENDED | RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES |
                         RTL_CLONE_PROCESS_FLAGS_NO_SYNCHRONIZE))
        return STATUS_INVALID_PARAMETER;

    if (ProcessFlags & RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES)
        Flags |= PROCESS_CREATE_FLAGS_INHERIT_HANDLES;

    Info.Size = sizeof(Info);
    Status = NtQueryInformationProcess(
        NtCurrentProcess(), ProcessImageInformation, &Info.ImageInformation, sizeof(Info.ImageInformation), NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Clone.Frame.Context = &RtlpCloneFrameContext;
    Clone.Flags = ProcessFlags;
    Clone.Locale = Teb->CurrentLocale;
#ifdef _M_IX86
    /* RtlCaptureContext on x86 only records integer and control registers. */
    Clone.Context.ContextFlags = SharedUserData->ProcessorFeatures[PF_XMMI_INSTRUCTIONS_AVAILABLE]
                                     ? CONTEXT_EXTENDED_REGISTERS
                                     : CONTEXT_FLOATING_POINT;
    Status = NtGetContextThread(NtCurrentThread(), &Clone.Context);
    if (!NT_SUCCESS(Status))
        return Status;
    Clone.Context.ContextFlags |= CONTEXT_FULL;
    RtlpCaptureCloneContext(&Clone.Context);
#else
    RtlCaptureContext(&Clone.Context);
#endif
    if (Clone.Cloned)
        return STATUS_PROCESS_CLONED;

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, ProcessSecurityDescriptor);
    if (!(ProcessFlags & RTL_CLONE_PROCESS_FLAGS_NO_SYNCHRONIZE))
        RtlpAcquireProcessLocks();

    /* Publish the continuation only in the calling thread's TEB. */
    RtlPushFrame(&Clone.Frame);
    InitialTeb.StackBase = Teb->NtTib.StackBase;
    InitialTeb.StackLimit = Teb->NtTib.StackLimit;
    InitialTeb.AllocatedStackBase = Teb->DeallocationStack;
    Status = NtCreateProcessEx(
        &Info.ProcessHandle, PROCESS_ALL_ACCESS, &Attributes, NtCurrentProcess(), Flags, NULL, DebugPort, NULL, FALSE);
    RtlPopFrame(&Clone.Frame);
    if (!(ProcessFlags & RTL_CLONE_PROCESS_FLAGS_NO_SYNCHRONIZE))
        RtlpReleaseProcessLocks(FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, ThreadSecurityDescriptor);
    Status = NtCreateThread(
        &Info.ThreadHandle, THREAD_ALL_ACCESS, &Attributes, Info.ProcessHandle, &Info.ClientId, &Clone.Context,
        &InitialTeb, TRUE);
    if (NT_SUCCESS(Status))
    {
        _SEH2_VOLATILE NTSTATUS ExceptionCode;

        _SEH2_TRY
        {
            *ProcessInformation = Info;
        }
        _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
        {
            Status = ExceptionCode;
        }
        _SEH2_END;

        if (NT_SUCCESS(Status) && !(ProcessFlags & RTL_CLONE_PROCESS_FLAGS_CREATE_SUSPENDED))
            Status = NtResumeThread(Info.ThreadHandle, NULL);
    }

    if (!NT_SUCCESS(Status))
    {
        NtTerminateProcess(Info.ProcessHandle, Status);
        if (Info.ThreadHandle)
            NtClose(Info.ThreadHandle);
        NtClose(Info.ProcessHandle);
    }
    return Status;
}
