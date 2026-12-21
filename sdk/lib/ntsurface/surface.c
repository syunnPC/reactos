/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native display client
 */

#include <ndk/lpcfuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <reactos/subsys/surface.h>

static VOID
SurfaceHeader(PSURFACE_MESSAGE Message, ULONG Operation)
{
    Message->Header.u1.s1.TotalLength = sizeof(*Message);
    Message->Header.u1.s1.DataLength = sizeof(*Message) - sizeof(PORT_MESSAGE);
    Message->Version = SURFACE_PROTOCOL_VERSION;
    Message->Operation = Operation;
}

static NTSTATUS
SurfaceCall(HANDLE Port, PSURFACE_MESSAGE Message, ULONG Operation)
{
    NTSTATUS Status;

    SurfaceHeader(Message, Operation);
    Status = NtRequestWaitReplyPort(Port, &Message->Header, &Message->Header);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Message->Header.u1.s1.DataLength != sizeof(*Message) - sizeof(PORT_MESSAGE) ||
        Message->Header.u1.s1.TotalLength != sizeof(*Message) || Message->Version != SURFACE_PROTOCOL_VERSION ||
        Message->Operation != Operation)
        return STATUS_INVALID_MESSAGE;
    return Message->Status;
}

VOID NTAPI
NtSurfaceClose(PNT_SURFACE Surface)
{
    if (Surface->Port)
        NtClose(Surface->Port);
    RtlZeroMemory(Surface, sizeof(*Surface));
}

static NTSTATUS
SurfaceConnect(PHANDLE Port, PPORT_VIEW View)
{
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityIdentification, SECURITY_STATIC_TRACKING, TRUE};
    UNICODE_STRING Name;
    WCHAR Buffer[64];
    ULONG MaxMessage;
    NTSTATUS Status;

    SurfacePortName(&Name, Buffer);
    Status = NtConnectPort(Port, &Name, &Qos, View, NULL, &MaxMessage, NULL, NULL);
    if (NT_SUCCESS(Status) && MaxMessage != sizeof(SURFACE_MESSAGE))
    {
        NtClose(*Port);
        *Port = NULL;
        return STATUS_REVISION_MISMATCH;
    }
    return Status;
}

static NTSTATUS
SessionCall(PSURFACE_MESSAGE Message, ULONG Operation)
{
    HANDLE Port;
    NTSTATUS Status = SurfaceConnect(&Port, NULL);

    if (NT_SUCCESS(Status))
    {
        Status = SurfaceCall(Port, Message, Operation);
        NtClose(Port);
    }
    return Status;
}

static NTSTATUS
SurfaceSection(PHANDLE Section, SIZE_T Bytes)
{
    LARGE_INTEGER Size;

    Size.QuadPart = Bytes;
    return NtCreateSection(
        Section, SECTION_MAP_READ | SECTION_MAP_WRITE, NULL, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
}

static NTSTATUS
SurfaceMap(PHANDLE Port, SIZE_T Bytes, PVOID *Base)
{
    PORT_VIEW View = {0};
    NTSTATUS Status;

    *Base = NULL;
    if (!Bytes)
        return SurfaceConnect(Port, NULL);
    View.Length = sizeof(View);
    View.ViewSize = Bytes;
    Status = SurfaceSection(&View.SectionHandle, Bytes);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SurfaceConnect(Port, &View);
    NtClose(View.SectionHandle);
    if (NT_SUCCESS(Status))
        *Base = View.ViewBase;
    return Status;
}

NTSTATUS NTAPI
NtSurfaceOpenClipboard(PNT_SURFACE Surface)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status;

    RtlZeroMemory(Surface, sizeof(*Surface));
    Status = SurfaceConnect(&Surface->Port, NULL);
    if (NT_SUCCESS(Status))
    {
        Status = SurfaceCall(Surface->Port, &Message, SurfaceOpenClipboard);
        if (!NT_SUCCESS(Status))
            NtSurfaceClose(Surface);
    }
    return Status;
}

NTSTATUS NTAPI
NtSurfaceQueryClipboard(PNT_SURFACE Surface, NT_SURFACE_CLIPBOARD *Info)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status = SurfaceCall(Surface->Port, &Message, SurfaceQueryClipboard);

    if (NT_SUCCESS(Status))
        *Info = Message.Data.Clipboard;
    return Status;
}

static NTSTATUS
TransferClipboard(NT_SURFACE_CLIPBOARD *Info, PVOID Data, BOOLEAN Set)
{
    SURFACE_MESSAGE Message = {0};
    HANDLE Port;
    PVOID Base;
    ULONG Bytes, Returned;
    NTSTATUS Status;

    if (!SurfaceClipboardSize(Info, Set, &Bytes) || (Bytes && !Data))
        return STATUS_INVALID_PARAMETER;
    Status = SurfaceMap(&Port, Bytes, &Base);
    if (!NT_SUCCESS(Status))
        return Status;
    Message.Data.Clipboard = *Info;
    if (Set && Bytes)
        RtlCopyMemory(Base, Data, Bytes);
    Status = SurfaceCall(Port, &Message, Set ? SurfaceSetClipboard : SurfaceGetClipboard);
    if (NT_SUCCESS(Status) || Status == STATUS_BUFFER_TOO_SMALL)
    {
        if (Info->Formats != Message.Data.Clipboard.Formats ||
            !SurfaceClipboardSize(&Message.Data.Clipboard, Set, &Returned) ||
            (NT_SUCCESS(Status) && Returned > Bytes))
            Status = STATUS_INVALID_MESSAGE;
        else
        {
            *Info = Message.Data.Clipboard;
            if (!Set && NT_SUCCESS(Status) && Returned)
                RtlCopyMemory(Data, Base, Returned);
        }
    }
    NtClose(Port);
    return Status;
}

NTSTATUS NTAPI
NtSurfaceGetClipboard(NT_SURFACE_CLIPBOARD *Info, PVOID Data)
{
    return TransferClipboard(Info, Data, FALSE);
}

NTSTATUS NTAPI
NtSurfaceSetClipboard(NT_SURFACE_CLIPBOARD *Info, const VOID *Data)
{
    return TransferClipboard(Info, (PVOID)Data, TRUE);
}

static NTSTATUS
OpenWindow(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title, BOOLEAN WithPixels, PNT_SURFACE Owner)
{
    SURFACE_MESSAGE Message = {0};
    UNICODE_STRING Caption;
    SIZE_T Bytes;
    PVOID Base;
    NTSTATUS Status;

    RtlZeroMemory(Surface, sizeof(*Surface));
    if (!SurfaceValidSize(Width, Height))
        return STATUS_INVALID_PARAMETER;
    Status = RtlInitUnicodeStringEx(&Caption, Title);
    if (!NT_SUCCESS(Status))
        return Status;
    Bytes = WithPixels ? (SIZE_T)Width * Height * sizeof(ULONG) : 0;
    Status = SurfaceMap(&Surface->Port, max(Bytes, Caption.Length), &Base);
    if (!NT_SUCCESS(Status))
        return Status;

    Surface->Width = Width;
    Surface->Height = Height;
    Surface->Pixels = WithPixels ? Base : NULL;
    Message.Data.Create.Width = Width;
    Message.Data.Create.Height = Height;
    Message.Data.Create.TitleBytes = Caption.Length;
    if (Caption.Length)
        RtlCopyMemory(Base, Caption.Buffer, Caption.Length);
    if (Owner)
    {
        Message.Data.Create.ManagerId = Owner->ManagerId;
        Message.Data.Create.OwnerId = Owner->WindowId;
    }
    Status = SurfaceCall(
        Surface->Port, &Message,
        Owner        ? SurfaceCreatePopup
        : WithPixels ? SurfaceCreate
                     : SurfaceCreateWindow);
    if (Caption.Length)
        RtlZeroMemory(Base, Caption.Length);
    if (!NT_SUCCESS(Status))
        NtSurfaceClose(Surface);
    else
    {
        Surface->ManagerId = Message.Data.Submit.ManagerId;
        Surface->WindowId = Message.Data.Submit.WindowId;
    }
    return Status;
}

NTSTATUS NTAPI
NtSurfaceOpen(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title)
{
    return OpenWindow(Surface, Width, Height, Title, TRUE, NULL);
}

NTSTATUS NTAPI
NtSurfaceCreateWindow(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title)
{
    return OpenWindow(Surface, Width, Height, Title, FALSE, NULL);
}

NTSTATUS NTAPI
NtSurfaceCreatePopup(PNT_SURFACE Popup, PNT_SURFACE Owner, ULONG Width, ULONG Height, PCWSTR Title)
{
    if (!Owner || !Owner->WindowId)
        return STATUS_INVALID_HANDLE;
    return OpenWindow(Popup, Width, Height, Title, TRUE, Owner);
}

NTSTATUS NTAPI
NtSurfaceGetOutput(ULONG Index, NT_SURFACE_OUTPUT *Output)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status;

    Message.Data.OutputIndex = Index;
    Status = SessionCall(&Message, SurfaceGetOutput);
    if (NT_SUCCESS(Status))
        *Output = Message.Data.Output;
    return Status;
}

NTSTATUS NTAPI
NtSurfaceGetWindowOutput(PNT_SURFACE Surface, PULONG Index)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status = SurfaceCall(Surface->Port, &Message, SurfaceGetWindowOutput);

    if (NT_SUCCESS(Status))
        *Index = Message.Data.OutputIndex;
    return Status;
}

NTSTATUS NTAPI
NtSurfaceFullscreenOnOutput(PNT_SURFACE Surface, ULONG Index)
{
    SURFACE_MESSAGE Message = {0};

    Message.Data.OutputIndex = Index;
    return SurfaceCall(Surface->Port, &Message, SurfaceFullscreenOnOutput);
}

NTSTATUS NTAPI
NtSurfaceGetPlacement(PNT_SURFACE Surface, NT_SURFACE_PLACEMENT *Placement)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status = SurfaceCall(Surface->Port, &Message, SurfaceGetPlacement);
    if (NT_SUCCESS(Status))
        *Placement = Message.Data.Placement;
    return Status;
}

NTSTATUS NTAPI
NtSurfaceMoveResize(PNT_SURFACE Surface, LONG X, LONG Y, ULONG Width, ULONG Height)
{
    SURFACE_MESSAGE Message = {0};

    Message.Data.Placement.X = X;
    Message.Data.Placement.Y = Y;
    Message.Data.Placement.Width = Width;
    Message.Data.Placement.Height = Height;
    return SurfaceCall(Surface->Port, &Message, SurfaceMoveResize);
}

NTSTATUS NTAPI
NtSurfaceWindowAction(PNT_SURFACE Surface, NT_SURFACE_WINDOW_ACTION Action)
{
    SURFACE_MESSAGE Message = {0};
    Message.Data.Placement.State = Action;
    return SurfaceCall(Surface->Port, &Message, SurfaceWindowAction);
}

NTSTATUS NTAPI
NtSurfaceSetTitle(PNT_SURFACE Surface, PCWSTR Title)
{
    SURFACE_MESSAGE Message = {0};
    UNICODE_STRING Text;
    HANDLE Port;
    PVOID Base;
    NTSTATUS Status;

    Status = RtlInitUnicodeStringEx(&Text, Title);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SurfaceMap(&Port, Text.Length, &Base);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Text.Length)
        RtlCopyMemory(Base, Text.Buffer, Text.Length);
    Message.Data.Submit.ManagerId = Surface->ManagerId;
    Message.Data.Submit.WindowId = Surface->WindowId;
    Message.Data.Submit.Count = Text.Length;
    Status = SurfaceCall(Port, &Message, SurfaceSetTitle);
    NtClose(Port);
    return Status;
}

NTSTATUS NTAPI
NtSurfaceSetIcon(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer)
{
    SURFACE_MESSAGE Message = {0};

    if (Buffer->Busy)
        return STATUS_DEVICE_BUSY;
    Message.Data.Submit.ManagerId = Surface->ManagerId;
    Message.Data.Submit.WindowId = Surface->WindowId;
    return SurfaceCall(Buffer->Port, &Message, SurfaceSetIcon);
}

NTSTATUS NTAPI
NtSurfaceReconnect(PNT_SURFACE Surface, PCWSTR Title)
{
    NT_SURFACE Replacement;
    NTSTATUS Status;

    Status = OpenWindow(&Replacement, Surface->Width, Surface->Height, Title, Surface->Pixels != NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Surface->Pixels)
        RtlCopyMemory(Replacement.Pixels, Surface->Pixels, (SIZE_T)Surface->Width * Surface->Height * sizeof(ULONG));
    NtSurfaceClose(Surface);
    *Surface = Replacement;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
NtSurfacePresent(PNT_SURFACE Surface, const NT_SURFACE_RECT *Damage)
{
    SURFACE_MESSAGE Message = {0};

    if (!Surface->Pixels)
        return STATUS_INVALID_PARAMETER;
    if (Damage)
    {
        if (!SurfaceValidDamage(Surface->Width, Surface->Height, Damage))
            return STATUS_INVALID_PARAMETER;
        Message.Data.Damage = *Damage;
    }
    else
    {
        Message.Data.Damage.Width = Surface->Width;
        Message.Data.Damage.Height = Surface->Height;
    }
    return SurfaceCall(Surface->Port, &Message, SurfacePresent);
}

NTSTATUS NTAPI
NtSurfaceCreateBuffer(PNT_SURFACE_BUFFER Buffer, const NT_SURFACE_LAYOUT *Layout)
{
    NTSTATUS Status;

    RtlZeroMemory(Buffer, sizeof(*Buffer));
    if (!SurfaceValidLayout(Layout))
        return STATUS_INVALID_PARAMETER;
    Status = SurfaceSection(&Buffer->Section, (SIZE_T)Layout->Stride * Layout->Height);
    if (!NT_SUCCESS(Status))
        return Status;
    Buffer->Layout = *Layout;
    Status = NtSurfaceReconnectBuffer(Buffer);
    if (!NT_SUCCESS(Status))
        NtSurfaceDestroyBuffer(Buffer);
    return Status;
}

NTSTATUS NTAPI
NtSurfaceReconnectBuffer(PNT_SURFACE_BUFFER Buffer)
{
    SURFACE_MESSAGE Message = {0};
    PORT_VIEW View = {0};
    HANDLE Port;
    NTSTATUS Status;

    if (Buffer->Busy)
        return STATUS_DEVICE_BUSY;
    View.Length = sizeof(View);
    View.SectionHandle = Buffer->Section;
    View.ViewSize = (SIZE_T)Buffer->Layout.Stride * Buffer->Layout.Height;
    Status = SurfaceConnect(&Port, &View);
    if (!NT_SUCCESS(Status))
        return Status;
    Message.Data.Layout = Buffer->Layout;
    Status = SurfaceCall(Port, &Message, SurfaceCreateBuffer);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Port);
        return Status;
    }
    if (Buffer->Port)
        NtClose(Buffer->Port);
    Buffer->Port = Port;
    Buffer->Pixels = View.ViewBase;
    return STATUS_SUCCESS;
}

static NTSTATUS
SubmitBuffer(
    PNT_SURFACE Surface,
    PNT_SURFACE_BUFFER Buffer,
    const NT_SURFACE_RECT *Damage,
    ULONG Count,
    ULONG Operation,
    ULONG Tag)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status;
    ULONG Index;

    if (Buffer->Busy)
        return STATUS_DEVICE_BUSY;
    if (!Surface->WindowId || !Buffer->Port || (Count && !Damage))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Count; ++Index)
    {
        if (!SurfaceValidDamage(Buffer->Layout.Width, Buffer->Layout.Height, &Damage[Index]))
            return STATUS_INVALID_PARAMETER;
    }

    SurfaceHeader(&Message, SurfaceQueueDamage);
    for (Index = 0; Index < Count; ++Index)
    {
        Message.Data.Region.Index = Index;
        Message.Data.Region.Rect = Damage[Index];
        Status = NtRequestPort(Buffer->Port, &Message.Header);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    SurfaceHeader(&Message, Operation);
    Message.Data.Submit.ManagerId = Surface->ManagerId;
    Message.Data.Submit.WindowId = Surface->WindowId;
    Message.Data.Submit.Count = Count;
    Message.Data.Submit.Tag = Tag;
    Status = NtRequestPort(Buffer->Port, &Message.Header);
    if (NT_SUCCESS(Status))
        Buffer->Busy = TRUE;
    return Status;
}

NTSTATUS NTAPI
NtSurfaceSubmit(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer, const NT_SURFACE_RECT *Damage, ULONG Count)
{
    return SubmitBuffer(Surface, Buffer, Damage, Count, SurfaceSubmit, 0);
}

NTSTATUS NTAPI
NtSurfaceSubmitNotify(
    PNT_SURFACE Surface,
    PNT_SURFACE_BUFFER Buffer,
    const NT_SURFACE_RECT *Damage,
    ULONG Count,
    ULONG Tag)
{
    return SubmitBuffer(Surface, Buffer, Damage, Count, SurfaceSubmitNotify, Tag);
}

NTSTATUS NTAPI
NtSurfaceWaitBuffer(PNT_SURFACE_BUFFER Buffer)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status;

    if (!Buffer->Busy)
        return STATUS_SUCCESS;
    /* The release request follows the submission on the same FIFO port. */
    Status = SurfaceCall(Buffer->Port, &Message, SurfaceWaitBuffer);
    Buffer->Busy = FALSE;
    return Status;
}

VOID NTAPI
NtSurfaceDestroyBuffer(PNT_SURFACE_BUFFER Buffer)
{
    if (Buffer->Port)
        NtClose(Buffer->Port);
    if (Buffer->Section)
        NtClose(Buffer->Section);
    RtlZeroMemory(Buffer, sizeof(*Buffer));
}

NTSTATUS NTAPI
NtSurfaceSetBufferWallpaper(PNT_SURFACE_BUFFER Buffer)
{
    SURFACE_MESSAGE Message = {0};

    if (Buffer->Busy)
        return STATUS_DEVICE_BUSY;
    return SurfaceCall(Buffer->Port, &Message, SurfaceSetWallpaper);
}

NTSTATUS NTAPI
NtSurfaceSetWallpaper(PNT_SURFACE Surface)
{
    SURFACE_MESSAGE Message = {0};

    if (Surface)
        return SurfaceCall(Surface->Port, &Message, SurfaceSetWallpaper);
    return SessionCall(&Message, SurfaceClearWallpaper);
}

NTSTATUS NTAPI
NtSurfaceGetEvent(PNT_SURFACE Surface, BOOLEAN Wait, PNT_SURFACE_EVENT Event)
{
    SURFACE_MESSAGE Message = {0};
    NTSTATUS Status;

    Status = SurfaceCall(Surface->Port, &Message, Wait ? SurfaceWaitEvent : SurfacePollEvent);
    if (NT_SUCCESS(Status))
        *Event = Message.Data.Event;
    return Status;
}

NTSTATUS NTAPI
NtSurfaceWatchEvents(PNT_SURFACE Surface, PHANDLE Signal)
{
    SURFACE_MESSAGE Message = {0};
    WCHAR Buffer[64];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status = SurfaceCall(Surface->Port, &Message, SurfaceWatchEvents);

    if (!NT_SUCCESS(Status))
        return Status;
    SurfaceWatchName(&Name, Buffer, Message.Data.Watch);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    return NtOpenEvent(Signal, SYNCHRONIZE, &Attributes);
}
