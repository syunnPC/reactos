/*
 * PROJECT:         ReactOS Windows-Compatible Session Manager
 * LICENSE:         BSD 2-Clause License
 * FILE:            base/system/smss/smsbapi.c
 * PURPOSE:         Main SMSS Code
 * PROGRAMMERS:     Alex Ionescu
 */

/* INCLUDES *******************************************************************/

#include "smss.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ******************************************************************/

NTSTATUS
NTAPI
SmpSbCreateSession(IN ULONG MuSessionId,
                   IN PRTL_USER_PROCESS_INFORMATION ProcessInformation,
                   IN PCLIENT_ID DbgUiClientId)
{
    return SmpSbCreateSessionEx(MuSessionId, ProcessInformation, DbgUiClientId, NULL, NULL);
}

NTSTATUS
NTAPI
SmpSbCreateSessionEx(IN ULONG MuSessionId,
                     IN PRTL_USER_PROCESS_INFORMATION ProcessInformation,
                     IN PCLIENT_ID DbgUiClientId OPTIONAL,
                     IN PSMP_SUBSYSTEM Owner OPTIONAL,
                     OUT PULONG ForeignId OPTIONAL)
{
    NTSTATUS Status;
    ULONG ImageType = ProcessInformation->ImageInformation.SubSystemType;
    ULONG SessionId;
    PSMP_SUBSYSTEM Subsystem;
    SB_API_MSG Message = {0};
    PSB_CREATE_SESSION_MSG Create = &Message.u.CreateSession;
    HANDLE Process = NULL, Thread = NULL;

    if (ImageType == IMAGE_SUBSYSTEM_NATIVE)
        return Owner ? STATUS_INVALID_IMAGE_FORMAT : NtResumeThread(ProcessInformation->ThreadHandle, NULL);
    if (ImageType == IMAGE_SUBSYSTEM_UNKNOWN)
        return STATUS_INVALID_IMAGE_FORMAT;

    Subsystem = SmpLocateKnownSubSysByType(MuSessionId, ImageType);
    /* CSRSS registers once for both windowed and console applications. */
    if (!Subsystem && ImageType == IMAGE_SUBSYSTEM_WINDOWS_CUI)
        Subsystem = SmpLocateKnownSubSysByType(MuSessionId, IMAGE_SUBSYSTEM_WINDOWS_GUI);
    if (!Subsystem && SmpMinWin)
    {
        Status = SmpLoadDeferredSubsystem(MuSessionId, NULL, ImageType);
        if (!NT_SUCCESS(Status))
            return Status;
        Subsystem = SmpLocateKnownSubSysByType(MuSessionId, ImageType);
    }
    if (!Subsystem)
        return STATUS_NO_SUCH_PACKAGE;

    if (Subsystem == Owner)
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Done;
    }

    /* Registration reserves the type before the reverse connection completes. */
    Status = NtWaitForSingleObject(Subsystem->Event, FALSE, NULL);
    if (Status != STATUS_WAIT_0)
        goto Done;

    Status = SmpAllocateSessionId(Subsystem, ProcessInformation->ClientId.UniqueProcess, Owner, &SessionId);
    if (!NT_SUCCESS(Status))
        goto Done;

    Status = NtDuplicateObject(
        NtCurrentProcess(), ProcessInformation->ProcessHandle, Subsystem->ProcessHandle, &Process, 0, 0,
        DUPLICATE_SAME_ACCESS);
    if (!NT_SUCCESS(Status))
        goto Failed;

    Status = NtDuplicateObject(
        NtCurrentProcess(), ProcessInformation->ThreadHandle, Subsystem->ProcessHandle, &Thread, 0, 0,
        DUPLICATE_SAME_ACCESS);
    if (!NT_SUCCESS(Status))
        goto Failed;

    Create->SessionId = SessionId;
    Create->ProcessInfo = *ProcessInformation;
    Create->ProcessInfo.ProcessHandle = Process;
    Create->ProcessInfo.ThreadHandle = Thread;
    if (DbgUiClientId)
        Create->DbgUiClientId = *DbgUiClientId;

    Message.ApiNumber = SbpCreateSession;
    Message.h.u1.s1.TotalLength = FIELD_OFFSET(SB_API_MSG, u) + sizeof(*Create);
    Message.h.u1.s1.DataLength = Message.h.u1.s1.TotalLength - sizeof(Message.h);
    Status = NtRequestWaitReplyPort(Subsystem->SbApiPort, &Message.h, &Message.h);
    if (!NT_SUCCESS(Status))
    {
        /* Delivery is uncertain. Handle values may already have been reused. */
        if (SmpMinWin)
        {
            SmpRemoveSubsystem(Subsystem, Status);
            NtTerminateProcess(Subsystem->ProcessHandle, Status);
        }
        SmpDeleteSession(SessionId, Subsystem);
        goto Done;
    }

    if (Message.h.u1.s1.DataLength < FIELD_OFFSET(SB_API_MSG, u) - sizeof(Message.h) ||
        Message.ApiNumber != SbpCreateSession)
        Status = STATUS_REPLY_MESSAGE_MISMATCH;
    else
        Status = Message.ReturnValue;
    if (NT_SUCCESS(Status))
    {
        if (ForeignId)
        {
            SmpFinishForeignCreate(SessionId);
            *ForeignId = SessionId;
        }
        goto Done;
    }

Failed:
    /* The server acquires ownership only on a successful create reply. */
    if (Thread)
        NtDuplicateObject(Subsystem->ProcessHandle, Thread, NULL, NULL, 0, 0, DUPLICATE_CLOSE_SOURCE);
    if (Process)
        NtDuplicateObject(Subsystem->ProcessHandle, Process, NULL, NULL, 0, 0, DUPLICATE_CLOSE_SOURCE);
    SmpDeleteSession(SessionId, Subsystem);
Done:
    SmpDereferenceSubsystem(Subsystem);
    return Status;
}

NTSTATUS
NTAPI
SmpSbSessionControl(IN PSMP_SUBSYSTEM Server, IN SB_API_NUMBER Api, IN ULONG SessionId)
{
    SB_API_MSG Message = {0};
    NTSTATUS Status;

    Message.ApiNumber = Api;
    if (Api == SbpTerminateSession)
        Message.u.TerminateSession.SessionId = SessionId;
    else
        Message.u.ForeignSessionComplete.SessionId = SessionId;
    Message.h.u1.s1.TotalLength = FIELD_OFFSET(SB_API_MSG, u) + sizeof(ULONG);
    Message.h.u1.s1.DataLength = Message.h.u1.s1.TotalLength - sizeof(Message.h);
    Status = NtRequestWaitReplyPort(Server->SbApiPort, &Message.h, &Message.h);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Message.h.u1.s1.DataLength < FIELD_OFFSET(SB_API_MSG, u) - sizeof(Message.h) || Message.ApiNumber != Api)
        return STATUS_REPLY_MESSAGE_MISMATCH;
    return Message.ReturnValue;
}
