/*
 * PROJECT:         ReactOS Windows-Compatible Session Manager
 * LICENSE:         BSD 2-Clause License
 * FILE:            base/system/smss/smsessn.c
 * PURPOSE:         Main SMSS Code
 * PROGRAMMERS:     Alex Ionescu
 */

/* INCLUDES *******************************************************************/

#include "smss.h"

#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

typedef struct _SMP_SESSION
{
    LIST_ENTRY Entry;
    ULONG SessionId;
    PSMP_SUBSYSTEM Subsystem;
    PSMP_SUBSYSTEM Owner;
    BOOLEAN Creating;
    BOOLEAN Terminating;
    HANDLE ProcessId;
} SMP_SESSION, *PSMP_SESSION;

LIST_ENTRY SmpSessionListHead;
ULONG SmpNextSessionId;
HANDLE SmpSessionsObjectDirectory;

/* FUNCTIONS ******************************************************************/

BOOLEAN
NTAPI
SmpCheckDuplicateMuSessionId(IN ULONG MuSessionId)
{
    PSMP_SUBSYSTEM Subsystem;
    BOOLEAN FoundDuplicate = FALSE;
    PLIST_ENTRY NextEntry;

    /* Lock the subsystem database */
    RtlEnterCriticalSection(&SmpKnownSubSysLock);

    /* Scan each entry */
    NextEntry = SmpKnownSubSysHead.Flink;
    while (NextEntry != &SmpKnownSubSysHead)
    {
        /* Check if this entry has the same session ID */
        Subsystem = CONTAINING_RECORD(NextEntry, SMP_SUBSYSTEM, Entry);
        if (Subsystem->MuSessionId == MuSessionId)
        {
            /* Break out of here! */
            FoundDuplicate = TRUE;
            break;
        }

        /* Keep going */
        NextEntry = NextEntry->Flink;
    }

    /* Release the database and return the result */
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return FoundDuplicate;
}

PSMP_SESSION
NTAPI
SmpSessionIdToSession(IN ULONG SessionId)
{
    PSMP_SESSION Session, FoundSession = NULL;
    PLIST_ENTRY NextEntry;

    /* Loop the session list -- lock must already be held! */
    NextEntry = SmpSessionListHead.Flink;
    while (NextEntry != &SmpSessionListHead)
    {
        /* Check if this session's ID matches */
        Session = CONTAINING_RECORD(NextEntry, SMP_SESSION, Entry);
        if (Session->SessionId == SessionId)
        {
            /* Set this as the found session and break out */
            FoundSession = Session;
            break;
        }

        /* Keep going */
        NextEntry = NextEntry->Flink;
    }

    /* Return the session that was found and exit */
    return FoundSession;
}

NTSTATUS
NTAPI
SmpDeleteSession(IN ULONG SessionId, IN PSMP_SUBSYSTEM Subsystem)
{
    PSMP_SESSION Session;
    NTSTATUS Status = STATUS_NOT_FOUND;

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    Session = SmpSessionIdToSession(SessionId);
    if (Session)
    {
        if (Session->Subsystem == Subsystem)
        {
            RemoveEntryList(&Session->Entry);
            RtlFreeHeap(SmpHeap, 0, Session);
            Status = STATUS_SUCCESS;
        }
        else
        {
            Status = STATUS_ACCESS_DENIED;
        }
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Status;
}

/* Never wait on a subsystem's reply while holding the database lock or
 * servicing a port-close notification on an SM receiver thread. */
static VOID NTAPI
SmpNotifySessionPeer(PVOID Context)
{
    PSMP_SESSION Session = Context;
    PSMP_SUBSYSTEM Peer = Session->Owner ? Session->Owner : Session->Subsystem;

    SmpSbSessionControl(Peer, Session->Owner ? SbpForeignSessionComplete : SbpTerminateSession, Session->SessionId);
    SmpDereferenceSubsystem(Peer);
    RtlFreeHeap(SmpHeap, 0, Session);
}

static VOID
SmpUnlinkSession(PSMP_SESSION Session, PSMP_SUBSYSTEM Closing)
{
    PSMP_SUBSYSTEM Peer = NULL;

    RemoveEntryList(&Session->Entry);
    if (Session->Owner && !Session->Terminating)
    {
        if (Closing == Session->Owner)
        {
            Session->Owner = NULL;
            Peer = Session->Subsystem;
        }
        else
            Peer = Session->Owner;

        ++Peer->ReferenceCount;
        if (NT_SUCCESS(RtlQueueWorkItem(SmpNotifySessionPeer, Session, WT_EXECUTELONGFUNCTION)))
            return;
        SmpDereferenceSubsystem(Peer);
    }
    RtlFreeHeap(SmpHeap, 0, Session);
}

VOID
NTAPI
SmpFinishForeignCreate(ULONG SessionId)
{
    PSMP_SESSION Session;

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    Session = SmpSessionIdToSession(SessionId);
    if (Session)
    {
        Session->Creating = FALSE;
        if (Session->Owner->Terminating)
            SmpUnlinkSession(Session, Session->Owner);
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
}

NTSTATUS
NTAPI
SmpCompleteSession(IN ULONG SessionId, IN PSMP_SUBSYSTEM Server)
{
    PSMP_SESSION Session;
    NTSTATUS Status = STATUS_NOT_FOUND;

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    Session = SmpSessionIdToSession(SessionId);
    if (Session)
    {
        if (Session->Subsystem != Server)
            Status = STATUS_ACCESS_DENIED;
        else
        {
            SmpUnlinkSession(Session, Server);
            Status = STATUS_SUCCESS;
        }
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Status;
}

NTSTATUS
NTAPI
SmpTerminateSession(IN ULONG SessionId, IN PSMP_SUBSYSTEM Owner)
{
    PSMP_SESSION Session;
    PSMP_SUBSYSTEM Server = NULL;
    NTSTATUS Status = STATUS_NOT_FOUND;

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    Session = SmpSessionIdToSession(SessionId);
    if (Session)
    {
        if (Session->Owner != Owner)
            Status = STATUS_ACCESS_DENIED;
        else if (Session->Creating)
            Status = STATUS_DEVICE_BUSY;
        else if (Session->Terminating)
            Status = STATUS_PROCESS_IS_TERMINATING;
        else
        {
            Session->Terminating = TRUE;
            Server = Session->Subsystem;
            ++Server->ReferenceCount;
        }
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);

    if (Server)
    {
        Status = SmpSbSessionControl(Server, SbpTerminateSession, SessionId);
        RtlEnterCriticalSection(&SmpKnownSubSysLock);
        Session = SmpSessionIdToSession(SessionId);
        if (Session && Session->Subsystem == Server)
        {
            if (NT_SUCCESS(Status) || Owner->Terminating)
                SmpDeleteSession(SessionId, Server);
            else
                Session->Terminating = FALSE;
        }
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        SmpDereferenceSubsystem(Server);
    }
    return Status;
}

VOID
NTAPI
SmpDeleteSubsystemSessions(IN PSMP_SUBSYSTEM Subsystem)
{
    PLIST_ENTRY Entry;
    PSMP_SESSION Session;

    /* The subsystem is being removed under SmpKnownSubSysLock. */
    Entry = SmpSessionListHead.Flink;
    while (Entry != &SmpSessionListHead)
    {
        Session = CONTAINING_RECORD(Entry, SMP_SESSION, Entry);
        Entry = Entry->Flink;
        /* The create worker holds the owner reference until the server replies. */
        if (Session->Subsystem == Subsystem || (Session->Owner == Subsystem && !Session->Creating))
            SmpUnlinkSession(Session, Subsystem);
    }
}

NTSTATUS
NTAPI
SmpAllocateSessionId(IN PSMP_SUBSYSTEM Subsystem,
                     IN HANDLE ProcessId,
                     IN PSMP_SUBSYSTEM Owner OPTIONAL,
                     OUT PULONG SessionId)
{
    PSMP_SESSION Session;
    PLIST_ENTRY Entry;
    NTSTATUS Status;

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    Status = Owner && Owner->Terminating ? STATUS_PORT_DISCONNECTED : Subsystem->Status;
    if (!NT_SUCCESS(Status))
        goto Done;

    for (Entry = SmpSessionListHead.Flink; Entry != &SmpSessionListHead; Entry = Entry->Flink)
    {
        Session = CONTAINING_RECORD(Entry, SMP_SESSION, Entry);
        if (Session->ProcessId == ProcessId)
        {
            Status = STATUS_OBJECT_NAME_COLLISION;
            goto Done;
        }
    }

    Session = RtlAllocateHeap(SmpHeap, 0, sizeof(*Session));
    if (!Session)
    {
        Status = STATUS_NO_MEMORY;
        goto Done;
    }
    do
    {
        *SessionId = SmpNextSessionId++;
    } while (!*SessionId || SmpSessionIdToSession(*SessionId));

    Session->SessionId = *SessionId;
    Session->Subsystem = Subsystem;
    Session->Owner = Owner;
    Session->Creating = Owner != NULL;
    Session->Terminating = FALSE;
    Session->ProcessId = ProcessId;
    InsertTailList(&SmpSessionListHead, &Session->Entry);
Done:
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Status;
}

NTSTATUS
NTAPI
SmpGetProcessMuSessionId(IN HANDLE ProcessHandle,
                         OUT PULONG SessionId)
{
    NTSTATUS Status;
    ULONG ProcessSession;

    /* Query the kernel for the session ID */
    Status = NtQueryInformationProcess(ProcessHandle,
                                       ProcessSessionInformation,
                                       &ProcessSession,
                                       sizeof(ProcessSession),
                                       NULL);
    if (NT_SUCCESS(Status))
    {
        /* Copy it back into the buffer */
        *SessionId = ProcessSession;
    }
    else
    {
        /* Failure -- assume session zero */
        DPRINT1("SMSS: GetProcessMuSessionId, Process=%p, Status=%x\n",
                ProcessHandle, Status);
        *SessionId = 0;
    }

    /* Return result */
    return Status;
}

NTSTATUS
NTAPI
SmpSetProcessMuSessionId(IN HANDLE ProcessHandle,
                         IN ULONG SessionId)
{
    NTSTATUS Status;

    /* Tell the kernel about the session ID */
    Status = NtSetInformationProcess(ProcessHandle,
                                     ProcessSessionInformation,
                                     &SessionId,
                                     sizeof(SessionId));
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("SMSS: SetProcessMuSessionId, Process=%p, Status=%x\n",
                ProcessHandle, Status);
    }

    /* Return */
    return Status;
}
