/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel
 * FILE:            ntoskrnl/ex/win32k.c
 * PURPOSE:         Executive Win32 Object Support (Desktop/WinStation)
 * PROGRAMMERS:     Alex Ionescu (alex@relsoft.net)
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

typedef struct _WIN32_KERNEL_OBJECT_HEADER
{
    ULONG SessionId;
} WIN32_KERNEL_OBJECT_HEADER, *PWIN32_KERNEL_OBJECT_HEADER;


/* DATA **********************************************************************/

POBJECT_TYPE ExWindowStationObjectType = NULL;
POBJECT_TYPE ExDesktopObjectType = NULL;

GENERIC_MAPPING ExpWindowStationMapping =
{
    STANDARD_RIGHTS_READ,
    STANDARD_RIGHTS_WRITE,
    STANDARD_RIGHTS_EXECUTE,
    STANDARD_RIGHTS_REQUIRED
};

GENERIC_MAPPING ExpDesktopMapping =
{
    STANDARD_RIGHTS_READ,
    STANDARD_RIGHTS_WRITE,
    STANDARD_RIGHTS_EXECUTE,
    STANDARD_RIGHTS_REQUIRED
};

/* FUNCTIONS ****************************************************************/

static
NTSTATUS
NTAPI
ExpWin32SessionCallout(
    _In_ PVOID Object,
    _In_ ULONG CalloutOffset,
    _Inout_opt_ PVOID Parameter)
{
    PWIN32_KERNEL_OBJECT_HEADER Win32ObjectHeader = Object;
    PWIN32_SESSION Session;
    PKWIN32_SESSION_CALLOUT Callout;
    PVOID SessionEntry;
    KAPC_STATE ApcState;
    NTSTATUS Status;

    Status = MmAttachSessionById(Win32ObjectHeader->SessionId, &SessionEntry, &ApcState);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Resolve the object method after attaching to the owning session. */
    Session = PsGetWin32Session();
    Status = STATUS_NOT_FOUND;
    if (Session)
    {
        Callout = *(PKWIN32_SESSION_CALLOUT *)((PUCHAR)&Session->Callouts + CalloutOffset);
        if (Callout)
            Status = Callout(Parameter);
    }

    /* Check if we have a session */
    if (SessionEntry != NULL)
    {
        /* Detach from the session and quit using it */
        MmDetachSession(SessionEntry, &ApcState);
        MmQuitNextSession(SessionEntry);
    }

    /* Return the callback status */
    return Status;
}

static
BOOLEAN
NTAPI
ExpDesktopOkToClose( IN PEPROCESS Process OPTIONAL,
                     IN PVOID Object,
                     IN HANDLE Handle,
                     IN KPROCESSOR_MODE AccessMode)
{
    WIN32_OKAYTOCLOSEMETHOD_PARAMETERS Parameters;
    NTSTATUS Status;

    Parameters.Process = Process;
    Parameters.Object = Object;
    Parameters.Handle = Handle;
    Parameters.PreviousMode = AccessMode;

    Status = ExpWin32SessionCallout(Object,
                                    FIELD_OFFSET(WIN32_CALLOUTS_FPNS, DesktopOkToCloseProcedure),
                                    &Parameters);

    return NT_SUCCESS(Status);
}

static
BOOLEAN
NTAPI
ExpWindowStationOkToClose( IN PEPROCESS Process OPTIONAL,
                     IN PVOID Object,
                     IN HANDLE Handle,
                     IN KPROCESSOR_MODE AccessMode)
{
    WIN32_OKAYTOCLOSEMETHOD_PARAMETERS Parameters;
    NTSTATUS Status;

    Parameters.Process = Process;
    Parameters.Object = Object;
    Parameters.Handle = Handle;
    Parameters.PreviousMode = AccessMode;

    Status = ExpWin32SessionCallout(Object,
                                    FIELD_OFFSET(WIN32_CALLOUTS_FPNS, WindowStationOkToCloseProcedure),
                                    &Parameters);

    return NT_SUCCESS(Status);
}

static
VOID
NTAPI
ExpWinStaObjectDelete(PVOID DeletedObject)
{
    WIN32_DELETEMETHOD_PARAMETERS Parameters;

    /* Fill out the callback structure */
    Parameters.Object = DeletedObject;

    ExpWin32SessionCallout(DeletedObject,
                           FIELD_OFFSET(WIN32_CALLOUTS_FPNS, WindowStationDeleteProcedure),
                           &Parameters);
}

static
NTSTATUS
NTAPI
ExpWinStaObjectParse(IN PVOID ParseObject,
                     IN PVOID ObjectType,
                     IN OUT PACCESS_STATE AccessState,
                     IN KPROCESSOR_MODE AccessMode,
                     IN ULONG Attributes,
                     IN OUT PUNICODE_STRING CompleteName,
                     IN OUT PUNICODE_STRING RemainingName,
                     IN OUT PVOID Context OPTIONAL,
                     IN PSECURITY_QUALITY_OF_SERVICE SecurityQos OPTIONAL,
                     OUT PVOID *Object)
{
    WIN32_PARSEMETHOD_PARAMETERS Parameters;

    /* Fill out the callback structure */
    Parameters.ParseObject = ParseObject;
    Parameters.ObjectType = ObjectType;
    Parameters.AccessState = AccessState;
    Parameters.AccessMode = AccessMode;
    Parameters.Attributes = Attributes;
    Parameters.CompleteName = CompleteName;
    Parameters.RemainingName = RemainingName;
    Parameters.Context = Context;
    Parameters.SecurityQos = SecurityQos;
    Parameters.Object = Object;

    return ExpWin32SessionCallout(ParseObject,
                                  FIELD_OFFSET(WIN32_CALLOUTS_FPNS, WindowStationParseProcedure),
                                  &Parameters);
}

static
VOID
NTAPI
ExpDesktopDelete(PVOID DeletedObject)
{
    WIN32_DELETEMETHOD_PARAMETERS Parameters;

    /* Fill out the callback structure */
    Parameters.Object = DeletedObject;

    ExpWin32SessionCallout(DeletedObject,
                           FIELD_OFFSET(WIN32_CALLOUTS_FPNS, DesktopDeleteProcedure),
                           &Parameters);
}

static
NTSTATUS
NTAPI
ExpDesktopOpen(IN OB_OPEN_REASON Reason,
               IN KPROCESSOR_MODE AccessMode,
               IN PEPROCESS Process OPTIONAL,
               IN PVOID ObjectBody,
               IN PACCESS_MASK GrantedAccess,
               IN ULONG HandleCount)
{
    WIN32_OPENMETHOD_PARAMETERS Parameters;

    Parameters.OpenReason = Reason;
    Parameters.Process = Process;
    Parameters.Object = ObjectBody;
    Parameters.GrantedAccess = *GrantedAccess;
    Parameters.HandleCount = HandleCount;

    return ExpWin32SessionCallout(ObjectBody,
                                  FIELD_OFFSET(WIN32_CALLOUTS_FPNS, DesktopOpenProcedure),
                                  &Parameters);
}

static
VOID
NTAPI
ExpDesktopClose(IN PEPROCESS Process OPTIONAL,
                IN PVOID Object,
                IN ACCESS_MASK GrantedAccess,
                IN ULONG_PTR ProcessHandleCount,
                IN ULONG_PTR SystemHandleCount)
{
    WIN32_CLOSEMETHOD_PARAMETERS Parameters;

    Parameters.Process = Process;
    Parameters.Object = Object;
    Parameters.AccessMask = GrantedAccess;
    Parameters.ProcessHandleCount = ProcessHandleCount;
    Parameters.SystemHandleCount = SystemHandleCount;

    ExpWin32SessionCallout(Object,
                           FIELD_OFFSET(WIN32_CALLOUTS_FPNS, DesktopCloseProcedure),
                           &Parameters);
}

CODE_SEG("PAGE")
BOOLEAN
NTAPI
ExpInitWin32ObjectTypes(VOID)
{
    OBJECT_TYPE_INITIALIZER ObjectTypeInitializer;
    UNICODE_STRING Name;
    NTSTATUS Status;
    PAGED_CODE();

    /* Object types are permanent and shared by all sessions. */
    if (ExDesktopObjectType)
        return TRUE;

    RtlZeroMemory(&ObjectTypeInitializer, sizeof(ObjectTypeInitializer));
    ObjectTypeInitializer.Length = sizeof(ObjectTypeInitializer);
    ObjectTypeInitializer.PoolType = NonPagedPool;
    ObjectTypeInitializer.SecurityRequired = TRUE;
    ObjectTypeInitializer.InvalidAttributes = OBJ_OPENLINK |
                                              OBJ_PERMANENT |
                                              OBJ_EXCLUSIVE;
    ObjectTypeInitializer.ValidAccessMask = STANDARD_RIGHTS_REQUIRED;

    /* A previous attempt may have failed creating the desktop type. */
    if (!ExWindowStationObjectType)
    {
        RtlInitUnicodeString(&Name, L"WindowStation");
        ObjectTypeInitializer.GenericMapping = ExpWindowStationMapping;
        ObjectTypeInitializer.DeleteProcedure = ExpWinStaObjectDelete;
        ObjectTypeInitializer.ParseProcedure = ExpWinStaObjectParse;
        ObjectTypeInitializer.OkayToCloseProcedure = ExpWindowStationOkToClose;
        Status = ObCreateObjectType(&Name, &ObjectTypeInitializer, NULL, &ExWindowStationObjectType);
        if (!NT_SUCCESS(Status))
            return FALSE;
    }

    /* Create desktop object type */
    RtlInitUnicodeString(&Name, L"Desktop");
    ObjectTypeInitializer.GenericMapping = ExpDesktopMapping;
    ObjectTypeInitializer.DeleteProcedure = ExpDesktopDelete;
    ObjectTypeInitializer.ParseProcedure = NULL;
    ObjectTypeInitializer.OkayToCloseProcedure = ExpDesktopOkToClose;
    ObjectTypeInitializer.OpenProcedure = ExpDesktopOpen;
    ObjectTypeInitializer.CloseProcedure = ExpDesktopClose;
    Status = ObCreateObjectType(&Name,
                                &ObjectTypeInitializer,
                                NULL,
                                &ExDesktopObjectType);
    return NT_SUCCESS(Status);
}

/* EOF */
