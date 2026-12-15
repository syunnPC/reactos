/*
 * PROJECT:     ReactOS Environment Subsystems
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native session management for environment subsystems
 */

#include <stdio.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>

#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/lpcfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/subsys/sm/smmsg.h>
#include "sbserver.h"

/* Slot zero wakes the waiter when the SB thread appends a new process. */
typedef struct _SB_WAIT_GROUP
{
    LIST_ENTRY Entry;
    ULONG Count;
    HANDLE Handles[MAXIMUM_WAIT_OBJECTS];
    ULONG SessionIds[MAXIMUM_WAIT_OBJECTS];
} SB_WAIT_GROUP, *PSB_WAIT_GROUP;

static LIST_ENTRY WaitGroups = {&WaitGroups, &WaitGroups};
static RTL_CRITICAL_SECTION SessionLock;
static HANDLE SmPort;

static ULONG
SbWaitForExit(PHANDLE Handles, ULONG Count)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    ULONG Index;

    Status = NtWaitForMultipleObjects(Count, Handles, WaitAny, FALSE, NULL);
    if ((ULONG)Status < Count)
        return Status;

    /* The kernel can run out of wait blocks. Single waits need none. */
    Timeout.QuadPart = 0;
    for (Index = 1; Index < Count; ++Index)
    {
        Status = NtWaitForSingleObject(Handles[Index], FALSE, &Timeout);
        if (Status != STATUS_TIMEOUT)
            return Index;
    }
    Timeout.QuadPart = -1000000;
    NtWaitForSingleObject(Handles[0], FALSE, &Timeout);
    return 0;
}

static VOID NTAPI
SbWaitForSessions(PVOID Parameter)
{
    PSB_WAIT_GROUP Group = Parameter;
    PROCESS_BASIC_INFORMATION Basic;
    ULONG Count, Index, SessionId;
    HANDLE Process;
    NTSTATUS Status;

    RtlEnterCriticalSection(&SessionLock);
    while (Group->Count > 1)
    {
        /* Only this worker removes handles from the snapshot being waited on. */
        Count = Group->Count;
        RtlLeaveCriticalSection(&SessionLock);
        Index = SbWaitForExit(Group->Handles, Count);
        RtlEnterCriticalSection(&SessionLock);
        if (!Index)
            continue;

        Process = Group->Handles[Index];
        SessionId = Group->SessionIds[Index];
        --Group->Count;
        Group->Handles[Index] = Group->Handles[Group->Count];
        Group->SessionIds[Index] = Group->SessionIds[Group->Count];
        RtlLeaveCriticalSection(&SessionLock);

        Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
        Status = SmSessionComplete(SmPort, SessionId, NT_SUCCESS(Status) ? Basic.ExitStatus : Status);
        NtClose(Process);
        if (!NT_SUCCESS(Status))
            DbgPrint("SB: Cannot complete session %lu, status %lx\n", SessionId, Status);

        RtlEnterCriticalSection(&SessionLock);
    }
    RemoveEntryList(&Group->Entry);
    RtlLeaveCriticalSection(&SessionLock);
    NtClose(Group->Handles[0]);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Group);
}

static NTSTATUS
SbGetWaitGroup(PSB_WAIT_GROUP *Result)
{
    PSB_WAIT_GROUP Group;
    PLIST_ENTRY Entry;
    NTSTATUS Status;

    for (Entry = WaitGroups.Flink; Entry != &WaitGroups; Entry = Entry->Flink)
    {
        Group = CONTAINING_RECORD(Entry, SB_WAIT_GROUP, Entry);
        if (Group->Count < ARRAYSIZE(Group->Handles))
        {
            *Result = Group;
            return STATUS_SUCCESS;
        }
    }

    Group = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Group));
    if (!Group)
        return STATUS_NO_MEMORY;

    Group->Count = 1;
    Status = NtCreateEvent(&Group->Handles[0], EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE);
    if (NT_SUCCESS(Status))
    {
        Status = RtlQueueWorkItem(SbWaitForSessions, Group, WT_EXECUTELONGFUNCTION);
        if (NT_SUCCESS(Status))
        {
            InsertTailList(&WaitGroups, &Group->Entry);
            *Result = Group;
            return STATUS_SUCCESS;
        }
        NtClose(Group->Handles[0]);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Group);
    return Status;
}

static NTSTATUS
SbCreateSession(PSB_CREATE_SESSION_MSG Session)
{
    PRTL_USER_PROCESS_INFORMATION Process = &Session->ProcessInfo;
    PSB_WAIT_GROUP Group;
    LARGE_INTEGER Timeout = {0};
    ULONG SuspendCount;
    NTSTATUS Status;

    if (Process->ImageInformation.SubSystemType != SbImageType)
        return STATUS_INVALID_IMAGE_FORMAT;

    Status = SbValidateImage(Process->ProcessHandle);
    if (!NT_SUCCESS(Status))
        return Status;

    /* A handle without SYNCHRONIZE must never invalidate a shared wait. */
    Status = NtWaitForSingleObject(Process->ProcessHandle, FALSE, &Timeout);
    if (Status != STATUS_TIMEOUT)
        return NT_SUCCESS(Status) ? STATUS_PROCESS_IS_TERMINATING : Status;

    RtlEnterCriticalSection(&SessionLock);
    Status = SbGetWaitGroup(&Group);
    if (NT_SUCCESS(Status))
    {
        Status = NtResumeThread(Process->ThreadHandle, &SuspendCount);
        if (NT_SUCCESS(Status) && SuspendCount != 1)
            Status = STATUS_INVALID_DEVICE_STATE;
        if (NT_SUCCESS(Status))
        {
            NtClose(Process->ThreadHandle);
            Group->SessionIds[Group->Count] = Session->SessionId;
            Group->Handles[Group->Count++] = Process->ProcessHandle;
            NtSetEvent(Group->Handles[0], NULL);
        }
    }
    RtlLeaveCriticalSection(&SessionLock);

    /* SMSS reclaims both handles on rejection. */
    return Status;
}

static NTSTATUS
SbTerminateSession(ULONG SessionId)
{
    PLIST_ENTRY Entry;
    PSB_WAIT_GROUP Group;
    ULONG Index;
    NTSTATUS Status = STATUS_NOT_FOUND;

    RtlEnterCriticalSection(&SessionLock);
    for (Entry = WaitGroups.Flink; Entry != &WaitGroups; Entry = Entry->Flink)
    {
        Group = CONTAINING_RECORD(Entry, SB_WAIT_GROUP, Entry);
        for (Index = 1; Index < Group->Count; ++Index)
        {
            if (Group->SessionIds[Index] == SessionId)
            {
                Status = NtTerminateProcess(Group->Handles[Index], STATUS_CANCELLED);
                goto Done;
            }
        }
    }
Done:
    RtlLeaveCriticalSection(&SessionLock);
    return Status;
}

static NTSTATUS
SbDispatch(PSB_API_MSG Message)
{
    ULONG Length = Message->h.u1.s1.DataLength;
    ULONG Header = FIELD_OFFSET(SB_API_MSG, u) - sizeof(PORT_MESSAGE);

    if (Length < Header)
        return STATUS_INFO_LENGTH_MISMATCH;
    switch (Message->ApiNumber)
    {
        case SbpCreateSession:
            if (Length < Header + sizeof(Message->u.CreateSession))
                return STATUS_INFO_LENGTH_MISMATCH;
            return SbCreateSession(&Message->u.CreateSession);

        case SbpTerminateSession:
            if (Length < Header + sizeof(Message->u.TerminateSession))
                return STATUS_INFO_LENGTH_MISMATCH;
            return SbTerminateSession(Message->u.TerminateSession.SessionId);

        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS
SbServe(HANDLE Listener, HANDLE ManagerId)
{
    SB_API_MSG Message;
    HANDLE Connection = NULL, Port;
    NTSTATUS Status;
    BOOLEAN Accept;

    for (;;)
    {
        Status = NtReplyWaitReceivePort(Listener, NULL, NULL, &Message.h);
        if (!NT_SUCCESS(Status))
            return Status;

        if (Message.h.u2.s2.Type == LPC_CONNECTION_REQUEST)
        {
            Accept = !Connection && Message.h.ClientId.UniqueProcess == ManagerId;
            Status = NtAcceptConnectPort(&Port, NULL, &Message.h, Accept, NULL, NULL);
            if (!Accept)
                continue;
            if (!NT_SUCCESS(Status))
                return Status;
            Connection = Port;
            Status = NtCompleteConnectPort(Connection);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        else if (Message.h.u2.s2.Type == LPC_PORT_CLOSED)
        {
            return STATUS_PORT_DISCONNECTED;
        }
        else if (Message.h.u2.s2.Type == LPC_REQUEST)
        {
            Message.ReturnValue =
                Message.h.ClientId.UniqueProcess == ManagerId ? SbDispatch(&Message) : STATUS_ACCESS_DENIED;
            Status = NtReplyPort(Connection, &Message.h);
            if (!NT_SUCCESS(Status))
                return Status;
        }
    }
}

static NTSTATUS
SbInitialize(VOID)
{
    PROCESS_BASIC_INFORMATION Basic;
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name;
    WCHAR Buffer[64];
    HANDLE Listener;
    NTSTATUS Status;

    Status = RtlInitializeCriticalSection(&SessionLock);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    _snwprintf(Buffer, ARRAYSIZE(Buffer), L"\\SbApiPort%p", NtCurrentTeb()->ClientId.UniqueProcess);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    Status = NtCreatePort(&Listener, &Attributes, sizeof(SB_CONNECTION_INFO), sizeof(SB_API_MSG), 0);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SmConnectToSm(&Name, Listener, SbImageType, &SmPort);
    if (!NT_SUCCESS(Status))
        return Status;

    return SbServe(Listener, (HANDLE)Basic.InheritedFromUniqueProcessId);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    NTSTATUS Status = SbInitialize();
    NtTerminateProcess(NtCurrentProcess(), Status);
}
