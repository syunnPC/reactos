/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * PURPOSE:          Session stuff
 * FILE:             win32ss/user/ntuser/session.c
 * PROGRAMER:        Gunnar
 */

#include <win32k.h>

HANDLE *UserSessionHeap(VOID)
{
    return &UserSession()->Heap;
}

PVOID *UserSessionHeapSection(VOID)
{
    return &UserSession()->HeapSection;
}

PUSER_HANDLE_TABLE *UserSessionHandles(VOID)
{
    return &UserSession()->Handles;
}

static VOID NTAPI
UserDeleteSession(PVOID Data)
{
    PUSER_SESSION Session = Data;

    if (Session->Display && Session->Id)
        MDEVOBJ_vDestroy(Session->Display);
    if (Session->InputTimer)
    {
        KeCancelTimer(Session->InputTimer);
        ExFreePoolWithTag(Session->InputTimer, USERTAG_SYSTEM);
    }
    if (Session->DesktopStarted)
        ExFreePoolWithTag(Session->DesktopStarted, USERTAG_EVENT);
    if (Session->StationHandle)
        ZwClose(Session->StationHandle);
    RtlFreeUnicodeString(&Session->StationDirectory);
    if (Session->ApiPort)
        ObDereferenceObject(Session->ApiPort);
    if (Session->CsrProcess)
        ObDereferenceObject(Session->CsrProcess);
    if (Session->Atoms)
        RtlDestroyAtomTable(Session->Atoms);
    if (Session->ReferencesSection)
        EngFreeSectionMem(Session->ReferencesSection, NULL);
    if (Session->GdiSection)
        ObDereferenceObject(Session->GdiSection);
    if (Session->HeapSection)
        ObDereferenceObject(Session->HeapSection);
    ExFreePoolWithTag(Session, USERTAG_SYSTEM);
}

NTSTATUS
UserInitializeSession(VOID)
{
    PUSER_SESSION Session;
    PVOID Base = NULL;
    NTSTATUS Status;

    ASSERT(UserIsEnteredExclusive());
    Session = UserSession();
    if (Session)
        return Session->InitializationStatus;

    Session = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Session), USERTAG_SYSTEM);
    if (!Session)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Session, sizeof(*Session));
    Session->Id = PsGetCurrentProcessSessionId();
    Session->InitializationStatus = STATUS_INSUFFICIENT_RESOURCES;
    Session->Resolution.cx = 1024;
    Session->Resolution.cy = 768;
    KeInitializeEvent(&Session->VirtualKeyboard, SynchronizationEvent, FALSE);
    Session->KeyboardEvent = &Session->VirtualKeyboard;
    InitializeListHead(&Session->SentMessages);
    InitializeListHead(&Session->DceList);
    InitializeListHead(&Session->DwmDesktopList);
    InitializeListHead(&Session->TimerList);
    Status = PsSetWin32SessionData(Session, UserDeleteSession);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Session, USERTAG_SYSTEM);
        return Status;
    }

    Session->Heap = UserCreateHeap(&Session->HeapSection, &Base, 1024 * 1024);
    if (!Session->Heap)
        return Session->InitializationStatus;

    Session->ServerInfo = UserHeapAlloc(sizeof(SERVERINFO));
    if (!Session->ServerInfo)
        return Session->InitializationStatus;
    RtlZeroMemory(Session->ServerInfo, sizeof(SERVERINFO));

    Status = InitGdiHandleTable();
    if (NT_SUCCESS(Status) && Session->Id)
    {
        CreateStockObjects();
        CreateSysColorObjects();
        Status = InitUserImpl();
        if (NT_SUCCESS(Status))
            Status = InitDesktopImpl();
        if (NT_SUCCESS(Status))
            Status = InitInputImpl();
    }
    Session->InitializationStatus = Status;
    return Status;
}


/* FUNCTIONS *******************************************************************/

NTSTATUS FASTCALL
InitSessionImpl(VOID)
{
   return RtlCreateAtomTable(37, &gAtomTable);
}

