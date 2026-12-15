/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ALPC port sections, shared views and message reserves
 */

#include <ntoskrnl.h>
#include <internal/alpc.h>
#define NDEBUG
#include <debug.h>

#define TAG_ALPC_RESOURCE 'rpLA'
#define ALPC_RESERVE_BIT 0x80000000UL

typedef enum _ALPCP_RESOURCE_TYPE
{
    AlpcSection,
    AlpcView,
    AlpcReserve
} ALPCP_RESOURCE_TYPE;

typedef struct _ALPCP_RESOURCE
{
    LIST_ENTRY Link;
    ALPCP_RESOURCE_TYPE Type;
    PEPROCESS Process;
    LONG References;
    ULONG Id;
    SIZE_T Charge;
    SIZE_T Size;
    BOOLEAN Linked;
    BOOLEAN Ready;
} ALPCP_RESOURCE, *PALPCP_RESOURCE;

typedef struct _ALPCP_SECTION
{
    ALPCP_RESOURCE Resource;
    PSECTION Object;
    BOOLEAN Secure;
} ALPCP_SECTION, *PALPCP_SECTION;

struct _ALPCP_VIEW
{
    ALPCP_RESOURCE Resource;
    PALPCP_SECTION Section;
    PALPCP_PORT Port;
    PVOID Base;
    BOOLEAN Remote;
    PALPCP_VIEW Transfer;
    ULONG Flags;
};

struct _ALPCP_RESERVE
{
    ALPCP_RESOURCE Resource;
    LONG Busy;
    ALPCP_MESSAGE Message;
};

static LONG AlpcpResourceId;

static NTSTATUS
AlpcpAllocateResource(ALPCP_RESOURCE_TYPE Type, SIZE_T Charge, SIZE_T Size, PVOID *Result)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PALPCP_RESOURCE Resource;
    NTSTATUS Status;

    Status = PsChargeProcessPoolQuota(Process, PagedPool, Charge);
    if (!NT_SUCCESS(Status))
        return Status;

    Resource = ExAllocatePoolWithTag(PagedPool, Charge, TAG_ALPC_RESOURCE);
    if (!Resource)
    {
        PsReturnPoolQuota(Process, PagedPool, Charge);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Resource, Charge);
    ObReferenceObject(Process);
    Resource->Type = Type;
    Resource->Process = Process;
    Resource->References = 1;
    Resource->Charge = Charge;
    Resource->Size = Size;
    *Result = Resource;
    return STATUS_SUCCESS;
}

/* A message may outlive either port. Only the port list owns the mapping. */
static VOID
AlpcpReleaseResource(PALPCP_RESOURCE Resource)
{
    if (InterlockedDecrement(&Resource->References))
        return;

    if (Resource->Type == AlpcView)
        AlpcpReleaseResource(&((PALPCP_VIEW)Resource)->Section->Resource);
    else if (Resource->Type == AlpcSection)
        ObDereferenceObjectDeferDelete(((PALPCP_SECTION)Resource)->Object);
    PsReturnPoolQuota(Resource->Process, PagedPool, Resource->Charge);
    ObDereferenceObjectDeferDelete(Resource->Process);
    ExFreePoolWithTag(Resource, TAG_ALPC_RESOURCE);
}

static PALPCP_RESOURCE
AlpcpFindResource(PALPCP_PORT Port, ALPCP_RESOURCE_TYPE Type, PVOID Key)
{
    PLIST_ENTRY Entry;
    PALPCP_RESOURCE Resource;

    for (Entry = Port->Resources.Flink; Entry != &Port->Resources; Entry = Entry->Flink)
    {
        Resource = CONTAINING_RECORD(Entry, ALPCP_RESOURCE, Link);
        if (Resource->Type != Type || Resource->Process != PsGetCurrentProcess())
            continue;
        if (Type == AlpcView ? ((PALPCP_VIEW)Resource)->Base == Key : UlongToHandle(Resource->Id) == Key)
            return Resource;
    }
    return NULL;
}

static SIZE_T
AlpcpSectionCharge(PALPCP_RESOURCE Resource)
{
    if (Resource->Type == AlpcSection || (Resource->Type == AlpcView && ((PALPCP_VIEW)Resource)->Remote))
        return Resource->Size;
    return 0;
}

static BOOLEAN
AlpcpSizeAllowed(PALPC_PORT_ATTRIBUTES Attributes, ALPCP_RESOURCE_TYPE Type, SIZE_T Size)
{
    if (Type == AlpcReserve)
        return Size <= Attributes->MaxMessageLength;
    if (Type == AlpcSection)
        return !Attributes->MaxSectionSize || Size <= Attributes->MaxSectionSize;
    return !Attributes->MaxViewSize || Size <= Attributes->MaxViewSize;
}

BOOLEAN
AlpcpViewAllowed(PALPCP_PORT Port, PALPCP_VIEW View)
{
    SIZE_T Size = View->Resource.Size;

    return AlpcpSizeAllowed(&Port->Attributes, AlpcView, Size) &&
           AlpcpSizeAllowed(&Port->ConnectionPort->Attributes, AlpcView, Size);
}

BOOLEAN
AlpcpCheckResourceLimits(PALPCP_PORT Port, PALPC_PORT_ATTRIBUTES Attributes)
{
    PLIST_ENTRY Entry;
    PALPCP_RESOURCE Resource;

    if (Attributes->MaxTotalSectionSize && Port->TotalSectionSize > Attributes->MaxTotalSectionSize)
        return FALSE;
    for (Entry = Port->Resources.Flink; Entry != &Port->Resources; Entry = Entry->Flink)
    {
        Resource = CONTAINING_RECORD(Entry, ALPCP_RESOURCE, Link);
        if (!AlpcpSizeAllowed(Attributes, Resource->Type, Resource->Size))
            return FALSE;
    }
    return TRUE;
}

static NTSTATUS
AlpcpCheckCharge(PALPCP_PORT Port, SIZE_T SectionSize, SIZE_T PoolCharge)
{
    SIZE_T Limit = Port->Attributes.MaxTotalSectionSize;

    if (Port->Disconnected)
        return STATUS_PORT_DISCONNECTED;
    if (!Limit)
        Limit = MAXULONG_PTR;
    if (SectionSize > Limit - Port->TotalSectionSize || PoolCharge > Port->Attributes.MaxPoolUsage - Port->PoolUsage)
        return STATUS_QUOTA_EXCEEDED;
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpLinkResource(PALPCP_PORT Port, PALPCP_RESOURCE Resource)
{
    SIZE_T Size = AlpcpSectionCharge(Resource);
    NTSTATUS Status;

    Status = AlpcpCheckCharge(Port, Size, Resource->Charge);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!AlpcpSizeAllowed(&Port->Attributes, Resource->Type, Resource->Size))
    {
        if (Resource->Type == AlpcReserve)
            return STATUS_PORT_MESSAGE_TOO_LONG;
        if (Resource->Type == AlpcSection)
            return STATUS_SECTION_TOO_BIG;
        return STATUS_INVALID_VIEW_SIZE;
    }

    if (Resource->Type == AlpcView)
    {
        if (AlpcpFindResource(Port, AlpcView, ((PALPCP_VIEW)Resource)->Base))
            return STATUS_CONFLICTING_ADDRESSES;
    }
    else
    {
        do
        {
            Resource->Id = InterlockedIncrement(&AlpcpResourceId) & ~ALPC_RESERVE_BIT;
            if (Resource->Type == AlpcReserve)
                Resource->Id |= ALPC_RESERVE_BIT;
        } while (!Resource->Id || AlpcpFindResource(Port, Resource->Type, UlongToHandle(Resource->Id)));
    }

    Port->PoolUsage += Resource->Charge;
    Port->TotalSectionSize += Size;
    InterlockedIncrement(&Resource->References);
    InsertTailList(&Port->Resources, &Resource->Link);
    Resource->Linked = TRUE;
    return STATUS_SUCCESS;
}

static VOID
AlpcpUnlinkResource(PALPCP_PORT Port, PALPCP_RESOURCE Resource)
{
    RemoveEntryList(&Resource->Link);
    Resource->Linked = FALSE;
    Port->PoolUsage -= Resource->Charge;
    Port->TotalSectionSize -= AlpcpSectionCharge(Resource);
}

static VOID
AlpcpUnmapView(PALPCP_VIEW View)
{
    PEPROCESS Process = View->Resource.Process;

    if (ExAcquireRundownProtection(&Process->RundownProtect))
    {
        MmUnmapViewOfSectionIfMapped(Process, View->Base, View->Section->Object);
        ExReleaseRundownProtection(&Process->RundownProtect);
    }
}

static VOID
AlpcpDestroyResource(PALPCP_RESOURCE Resource)
{
    if (Resource->Type == AlpcView)
        AlpcpUnmapView((PALPCP_VIEW)Resource);
    AlpcpReleaseResource(Resource);
}

static VOID
AlpcpRemoveResources(PALPCP_PORT Port, PEPROCESS Process, PLIST_ENTRY Resources)
{
    PLIST_ENTRY Entry = Port->Resources.Flink;
    PALPCP_RESOURCE Resource;

    while (Entry != &Port->Resources)
    {
        Resource = CONTAINING_RECORD(Entry, ALPCP_RESOURCE, Link);
        Entry = Entry->Flink;
        if (Process && Process != Resource->Process)
            continue;
        AlpcpUnlinkResource(Port, Resource);
        InsertTailList(Resources, &Resource->Link);
    }
}

VOID
AlpcpDetachResources(PALPCP_PORT Port, PLIST_ENTRY Resources)
{
    AlpcpRemoveResources(Port, NULL, Resources);
}

VOID
AlpcpFreeResources(PLIST_ENTRY Resources)
{
    PLIST_ENTRY Entry;

    while (!IsListEmpty(Resources))
    {
        Entry = RemoveHeadList(Resources);
        AlpcpDestroyResource(CONTAINING_RECORD(Entry, ALPCP_RESOURCE, Link));
    }
}

VOID
AlpcpCloseProcessResources(PALPCP_PORT Port, PEPROCESS Process)
{
    LIST_ENTRY Resources;

    InitializeListHead(&Resources);
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    AlpcpRemoveResources(Port, Process, &Resources);
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    AlpcpFreeResources(&Resources);
}

/* Publish the identifier only after all output writes have succeeded. */
static VOID
AlpcpFinishResource(PALPCP_PORT Port, PALPCP_RESOURCE Resource, BOOLEAN Commit)
{
    BOOLEAN Remove = FALSE;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    if (Resource->Linked)
    {
        if (Commit)
            Resource->Ready = TRUE;
        else
        {
            AlpcpUnlinkResource(Port, Resource);
            Remove = TRUE;
        }
    }
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);

    if (Remove)
        AlpcpDestroyResource(Resource);
    AlpcpReleaseResource(Resource);
}

static NTSTATUS
AlpcpDeleteResource(HANDLE PortHandle, ALPCP_RESOURCE_TYPE Type, PVOID Key)
{
    PALPCP_PORT Port;
    PALPCP_RESOURCE Resource;
    NTSTATUS Status;

    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Resource = AlpcpFindResource(Port, Type, Key);
    if (!Resource || !Resource->Ready)
        Status = Type == AlpcView ? STATUS_NOT_MAPPED_VIEW : STATUS_INVALID_HANDLE;
    else if (Type != AlpcView && Resource->References != 1)
        Status = STATUS_RESOURCE_IN_USE;
    else
        AlpcpUnlinkResource(Port, Resource);
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (NT_SUCCESS(Status))
        AlpcpDestroyResource(Resource);
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcCreatePortSection(
    HANDLE PortHandle,
    ULONG Flags,
    HANDLE SectionHandle,
    SIZE_T SectionSize,
    PALPC_HANDLE AlpcSectionHandle,
    PSIZE_T ActualSectionSize)
{
    PALPCP_PORT Port;
    PALPCP_SECTION Section;
    PSECTION Object;
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Size;
    HANDLE Id, Handle;
    NTSTATUS Status;
    ACCESS_MASK Access = SECTION_MAP_READ | SECTION_MAP_WRITE;

    if ((Flags & ~ALPC_CREATEPORTSECTIONFLG_SECURE) || (SectionHandle && Flags))
        return STATUS_INVALID_PARAMETER;
    if ((!SectionHandle && !SectionSize) || SectionSize > MAXLONG_PTR - (PAGE_SIZE - 1))
        return STATUS_INVALID_VIEW_SIZE;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;

    if (SectionHandle)
    {
        Status = ObReferenceObjectByHandle(
            SectionHandle, Access, MmSectionObjectType, KeGetPreviousMode(), (PVOID *)&Object, NULL);
        if (!NT_SUCCESS(Status))
            goto Exit;
        if (Object->u.Flags.Image || Object->u.Flags.PhysicalMemory || Object->u.Flags.NoCache ||
            Object->u.Flags.WriteCombined ||
            !(Object->InitialPageProtection & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)))
        {
            Status = STATUS_SECTION_PROTECTION;
            goto Release;
        }
        if (!SectionSize && Object->SizeOfSection.QuadPart <= MAXLONG_PTR - (PAGE_SIZE - 1))
            SectionSize = (SIZE_T)Object->SizeOfSection.QuadPart;
        if (!SectionSize || (LONGLONG)SectionSize > Object->SizeOfSection.QuadPart)
        {
            Status = STATUS_INVALID_VIEW_SIZE;
            goto Release;
        }
    }
    else
    {
        Size.QuadPart = PAGE_ROUND_UP(SectionSize);
        KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
        if (!AlpcpSizeAllowed(&Port->Attributes, AlpcSection, (SIZE_T)Size.QuadPart))
            Status = STATUS_SECTION_TOO_BIG;
        else
            Status = AlpcpCheckCharge(Port, (SIZE_T)Size.QuadPart, sizeof(*Section));
        KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
        if (!NT_SUCCESS(Status))
            goto Exit;

        /* Insert the section to charge the segment quota without giving the
         * caller an independent handle to the backing object. */
        InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        Status = ZwCreateSection(&Handle, Access, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
        if (!NT_SUCCESS(Status))
            goto Exit;
        Status = ObReferenceObjectByHandle(Handle, Access, MmSectionObjectType, KernelMode, (PVOID *)&Object, NULL);
        ZwClose(Handle);
        if (!NT_SUCCESS(Status))
            goto Exit;
    }

    SectionSize = PAGE_ROUND_UP(SectionSize);
    Status = AlpcpAllocateResource(AlpcSection, sizeof(*Section), SectionSize, (PVOID *)&Section);
    if (!NT_SUCCESS(Status))
        goto Release;
    Section->Object = Object;
    Section->Secure = !!Flags;
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Status = AlpcpLinkResource(Port, &Section->Resource);
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (NT_SUCCESS(Status))
    {
        Id = UlongToHandle(Section->Resource.Id);
        Status = AlpcpWrite(ActualSectionSize, &SectionSize, sizeof(SectionSize));
        if (NT_SUCCESS(Status))
            Status = AlpcpWrite(AlpcSectionHandle, &Id, sizeof(Id));
    }
    AlpcpFinishResource(Port, &Section->Resource, NT_SUCCESS(Status));
    goto Exit;

Release:
    ObDereferenceObject(Object);
Exit:
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcDeletePortSection(HANDLE PortHandle, ULONG Flags, ALPC_HANDLE SectionHandle)
{
    if (Flags)
        return STATUS_INVALID_PARAMETER;
    return AlpcpDeleteResource(PortHandle, AlpcSection, SectionHandle);
}

static NTSTATUS
AlpcpMapView(PALPCP_PORT Port, PALPCP_SECTION Section, SIZE_T Size, BOOLEAN Remote, PALPCP_VIEW *MappedView)
{
    PALPCP_VIEW View;
    LARGE_INTEGER Offset = {{0}};
    NTSTATUS Status;
    SIZE_T MapSize;
    ULONG AllocationType = Section->Secure ? SEC_NO_CHANGE : 0;

    if (!Size)
        Size = Section->Resource.Size;
    if (Size > Section->Resource.Size)
        return STATUS_INVALID_VIEW_SIZE;
    Size = PAGE_ROUND_UP(Size);
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    if (!AlpcpSizeAllowed(&Port->Attributes, AlpcView, Size) ||
        !AlpcpSizeAllowed(&Port->ConnectionPort->Attributes, AlpcView, Size))
        Status = STATUS_INVALID_VIEW_SIZE;
    else
        Status = AlpcpCheckCharge(Port, Remote ? Size : 0, sizeof(*View));
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = AlpcpAllocateResource(AlpcView, sizeof(*View), Size, (PVOID *)&View);
    if (!NT_SUCCESS(Status))
        return Status;
    InterlockedIncrement(&Section->Resource.References);
    View->Section = Section;
    View->Port = Port;
    View->Remote = Remote;
    MapSize = min((ULONGLONG)Section->Object->SizeOfSection.QuadPart, Size);
    Status = MmMapViewOfSection(
        Section->Object, View->Resource.Process, &View->Base, 0, 0, &Offset, &MapSize, ViewUnmap, AllocationType,
        PAGE_READWRITE);
    if (NT_SUCCESS(Status))
    {
        KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
        Status = AlpcpLinkResource(Port, &View->Resource);
        KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
        if (NT_SUCCESS(Status))
        {
            *MappedView = View;
            return STATUS_SUCCESS;
        }
        AlpcpUnmapView(View);
    }
    AlpcpReleaseResource(&View->Resource);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcCreateSectionView(HANDLE PortHandle, ULONG Flags, PALPC_DATA_VIEW_ATTR ViewAttributes)
{
    ALPC_DATA_VIEW_ATTR Data;
    PALPCP_PORT Port;
    PALPCP_SECTION Section;
    PALPCP_VIEW View;
    NTSTATUS Status;

    if (Flags)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpRead(&Data, ViewAttributes, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Data.Flags || Data.ViewBase)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Section = (PALPCP_SECTION)AlpcpFindResource(Port, AlpcSection, Data.SectionHandle);
    if (!Section || !Section->Resource.Ready)
        Status = STATUS_INVALID_HANDLE;
    else
        InterlockedIncrement(&Section->Resource.References);
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (NT_SUCCESS(Status))
    {
        Status = AlpcpMapView(Port, Section, Data.ViewSize, FALSE, &View);
        AlpcpReleaseResource(&Section->Resource);
        if (NT_SUCCESS(Status))
        {
            Data.ViewBase = View->Base;
            Data.ViewSize = View->Resource.Size;
            Status = AlpcpWrite(ViewAttributes, &Data, sizeof(Data));
            AlpcpFinishView(View, NT_SUCCESS(Status));
        }
    }

    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcDeleteSectionView(HANDLE PortHandle, ULONG Flags, PVOID ViewBase)
{
    if (Flags)
        return STATUS_INVALID_PARAMETER;
    return AlpcpDeleteResource(PortHandle, AlpcView, ViewBase);
}

static VOID
AlpcpReferenceView(PALPCP_VIEW View)
{
    ObReferenceObject(View->Port);
    InterlockedIncrement(&View->Resource.References);
}

VOID
AlpcpReleaseView(PALPCP_VIEW View)
{
    ObDereferenceObjectDeferDelete(View->Port);
    AlpcpReleaseResource(&View->Resource);
}

NTSTATUS
AlpcpCaptureView(PALPCP_PORT Port, PALPCP_MESSAGE Message, PALPC_DATA_VIEW_ATTR UserView)
{
    ALPC_DATA_VIEW_ATTR Data;
    PALPCP_VIEW View;
    NTSTATUS Status;

    Status = AlpcpRead(&Data, UserView, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Data.Flags & ~(ALPC_VIEWFLG_AUTO_RELEASE | ALPC_VIEWFLG_UNMAP_EXISTING | ALPC_VIEWFLG_NOT_SECURE))
        return STATUS_INVALID_PARAMETER;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    View = (PALPCP_VIEW)AlpcpFindResource(Port, AlpcView, Data.ViewBase);
    if (!View || !View->Resource.Ready || View->Remote ||
        (Data.SectionHandle && Data.SectionHandle != UlongToHandle(View->Section->Resource.Id)) ||
        (Data.ViewSize && Data.ViewSize != View->Resource.Size))
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else
    {
        AlpcpReferenceView(View);
        Message->View = View;
        Message->ViewFlags = Data.Flags;
    }
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    return Status;
}

NTSTATUS
AlpcpDeliverView(PALPCP_PORT Port, PALPCP_MESSAGE Message, PALPC_DATA_VIEW_ATTR UserView, PALPCP_VIEW *MappedView)
{
    ALPC_DATA_VIEW_ATTR Data = {0};
    PALPCP_VIEW Source = Message->View, View;
    NTSTATUS Status;

    Status = AlpcpMapView(Port, Source->Section, Source->Resource.Size, TRUE, &View);
    if (!NT_SUCCESS(Status))
        return Status;

    View->Flags = Message->ViewFlags;
    if (View->Flags & ALPC_VIEWFLG_AUTO_RELEASE)
    {
        AlpcpReferenceView(Source);
        View->Transfer = Source;
    }
    Data.ViewBase = View->Base;
    Data.ViewSize = View->Resource.Size;
    if (!Source->Section->Secure)
        Data.Flags = ALPC_VIEWFLG_NOT_SECURE;
    *MappedView = View;
    return AlpcpWrite(UserView, &Data, sizeof(Data));
}

VOID
AlpcpFinishView(PALPCP_VIEW View, BOOLEAN Commit)
{
    PALPCP_PORT Port = View->Port;
    PALPCP_VIEW Source = View->Transfer, Old;
    PLIST_ENTRY Entry;
    LIST_ENTRY Resources;

    if (Commit && (Source || (View->Flags & ALPC_VIEWFLG_UNMAP_EXISTING)))
    {
        InitializeListHead(&Resources);
        KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
        if (Source && Source->Resource.Linked)
        {
            AlpcpUnlinkResource(Source->Port, &Source->Resource);
            InsertTailList(&Resources, &Source->Resource.Link);
        }
        if (View->Flags & ALPC_VIEWFLG_UNMAP_EXISTING)
        {
            Entry = Port->Resources.Flink;
            while (Entry != &Port->Resources)
            {
                Old = CONTAINING_RECORD(Entry, ALPCP_VIEW, Resource.Link);
                Entry = Entry->Flink;
                if (Old->Resource.Type == AlpcView && Old->Resource.Ready && Old->Remote &&
                    Old->Resource.Process == View->Resource.Process && Old->Section == View->Section)
                {
                    AlpcpUnlinkResource(Port, &Old->Resource);
                    InsertTailList(&Resources, &Old->Resource.Link);
                }
            }
        }
        KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
        AlpcpFreeResources(&Resources);
    }
    if (Source)
    {
        View->Transfer = NULL;
        AlpcpReleaseView(Source);
    }
    AlpcpFinishResource(Port, &View->Resource, Commit);
}

NTSTATUS
NTAPI
NtAlpcCreateResourceReserve(HANDLE PortHandle, ULONG Flags, SIZE_T MessageSize, PULONG ResourceId)
{
    PALPCP_PORT Port;
    PALPCP_RESERVE Reserve;
    NTSTATUS Status;
    SIZE_T Charge;

    if (Flags || MessageSize < sizeof(PORT_MESSAGE))
        return STATUS_INVALID_PARAMETER;
    if (MessageSize > ALPC_MAXIMUM_MESSAGE_LENGTH)
        return STATUS_PORT_MESSAGE_TOO_LONG;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;

    Charge = FIELD_OFFSET(ALPCP_RESERVE, Message.Header) + MessageSize;
    Status = AlpcpAllocateResource(AlpcReserve, Charge, MessageSize, (PVOID *)&Reserve);
    if (NT_SUCCESS(Status))
    {
        KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
        Status = AlpcpLinkResource(Port, &Reserve->Resource);
        KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
        if (NT_SUCCESS(Status))
            Status = AlpcpWrite(ResourceId, &Reserve->Resource.Id, sizeof(ULONG));
        AlpcpFinishResource(Port, &Reserve->Resource, NT_SUCCESS(Status));
    }
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcDeleteResourceReserve(HANDLE PortHandle, ULONG Flags, ULONG ResourceId)
{
    if (Flags)
        return STATUS_INVALID_PARAMETER;
    return AlpcpDeleteResource(PortHandle, AlpcReserve, UlongToHandle(ResourceId));
}

NTSTATUS
AlpcpUseReserve(PALPCP_PORT Port, ULONG ResourceId, USHORT Length, PALPCP_MESSAGE *Message)
{
    PALPCP_RESERVE Reserve;
    NTSTATUS Status = STATUS_SUCCESS;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Reserve = (PALPCP_RESERVE)AlpcpFindResource(Port, AlpcReserve, UlongToHandle(ResourceId));
    if (!Reserve || !Reserve->Resource.Ready)
        Status = STATUS_INVALID_HANDLE;
    else if (Length > Reserve->Resource.Size)
        Status = STATUS_PORT_MESSAGE_TOO_LONG;
    else if (InterlockedCompareExchange(&Reserve->Busy, 1, 0))
        Status = STATUS_RESOURCE_IN_USE;
    else
    {
        InterlockedIncrement(&Reserve->Resource.References);
        RtlZeroMemory(&Reserve->Message, sizeof(Reserve->Message));
        Reserve->Message.Reserve = Reserve;
        *Message = &Reserve->Message;
    }
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    return Status;
}

VOID
AlpcpReturnReserve(PALPCP_MESSAGE Message)
{
    PALPCP_RESERVE Reserve = Message->Reserve;

    InterlockedExchange(&Reserve->Busy, 0);
    AlpcpReleaseResource(&Reserve->Resource);
}
