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

static NTSTATUS
OpenWindow(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title, BOOLEAN WithPixels)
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
    Status = SurfaceCall(Surface->Port, &Message, WithPixels ? SurfaceCreate : SurfaceCreateWindow);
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
    return OpenWindow(Surface, Width, Height, Title, TRUE);
}

NTSTATUS NTAPI
NtSurfaceCreateWindow(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title)
{
    return OpenWindow(Surface, Width, Height, Title, FALSE);
}

NTSTATUS NTAPI
NtSurfaceReconnect(PNT_SURFACE Surface, PCWSTR Title)
{
    NT_SURFACE Replacement;
    NTSTATUS Status;

    Status = OpenWindow(&Replacement, Surface->Width, Surface->Height, Title, Surface->Pixels != NULL);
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

NTSTATUS NTAPI
NtSurfaceSubmit(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer, const NT_SURFACE_RECT *Damage, ULONG Count)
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
    SurfaceHeader(&Message, SurfaceSubmit);
    Message.Data.Submit.ManagerId = Surface->ManagerId;
    Message.Data.Submit.WindowId = Surface->WindowId;
    Message.Data.Submit.Count = Count;
    Status = NtRequestPort(Buffer->Port, &Message.Header);
    if (NT_SUCCESS(Status))
        Buffer->Busy = TRUE;
    return Status;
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
    NTSTATUS Status;
    HANDLE Port;

    if (Surface)
        return SurfaceCall(Surface->Port, &Message, SurfaceSetWallpaper);

    Status = SurfaceConnect(&Port, NULL);
    if (NT_SUCCESS(Status))
    {
        Status = SurfaceCall(Port, &Message, SurfaceClearWallpaper);
        NtClose(Port);
    }
    return Status;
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
