/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native display client
 */

#include <ndk/lpcfuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <reactos/subsys/surface.h>

static NTSTATUS
SurfaceCall(HANDLE Port, PSURFACE_MESSAGE Message, ULONG Operation)
{
    NTSTATUS Status;

    Message->Header.u1.s1.TotalLength = sizeof(*Message);
    Message->Header.u1.s1.DataLength = sizeof(*Message) - sizeof(PORT_MESSAGE);
    Message->Version = SURFACE_PROTOCOL_VERSION;
    Message->Operation = Operation;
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

NTSTATUS NTAPI
NtSurfaceOpen(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title)
{
    SURFACE_MESSAGE Message = {0};
    PORT_VIEW View = {0};
    UNICODE_STRING Caption;
    LARGE_INTEGER Size;
    NTSTATUS Status;

    RtlZeroMemory(Surface, sizeof(*Surface));
    if (!SurfaceValidSize(Width, Height))
        return STATUS_INVALID_PARAMETER;
    Status = RtlInitUnicodeStringEx(&Caption, Title);
    if (!NT_SUCCESS(Status))
        return Status;
    Size.QuadPart = max((ULONGLONG)Width * Height * sizeof(ULONG), Caption.Length);
    View.Length = sizeof(View);
    View.ViewSize = (SIZE_T)Size.QuadPart;
    Status = NtCreateSection(
        &View.SectionHandle, SECTION_MAP_READ | SECTION_MAP_WRITE, NULL, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SurfaceConnect(&Surface->Port, &View);
    NtClose(View.SectionHandle);
    if (!NT_SUCCESS(Status))
        return Status;

    Surface->Width = Width;
    Surface->Height = Height;
    Surface->Pixels = View.ViewBase;
    Message.Data.Create.Width = Width;
    Message.Data.Create.Height = Height;
    Message.Data.Create.TitleBytes = Caption.Length;
    if (Caption.Length)
        RtlCopyMemory(View.ViewBase, Caption.Buffer, Caption.Length);
    Status = SurfaceCall(Surface->Port, &Message, SurfaceCreate);
    RtlZeroMemory(View.ViewBase, Caption.Length);
    if (!NT_SUCCESS(Status))
        NtSurfaceClose(Surface);
    return Status;
}

NTSTATUS NTAPI
NtSurfaceReconnect(PNT_SURFACE Surface, PCWSTR Title)
{
    NT_SURFACE Replacement;
    NTSTATUS Status;

    Status = NtSurfaceOpen(&Replacement, Surface->Width, Surface->Height, Title);
    if (!NT_SUCCESS(Status))
        return Status;
    RtlCopyMemory(Replacement.Pixels, Surface->Pixels, (SIZE_T)Surface->Width * Surface->Height * sizeof(ULONG));
    NtSurfaceClose(Surface);
    *Surface = Replacement;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
NtSurfacePresent(PNT_SURFACE Surface, const NT_SURFACE_RECT *Damage)
{
    SURFACE_MESSAGE Message = {0};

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
