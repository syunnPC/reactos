/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native surface port, shared section snapshots and event delivery
 */

#include "desktop.h"
#include <ndk/exfuncs.h>
#include <ndk/mmfuncs.h>
#include <winbase.h>

static ULONG LastWindowId;

static ULONG
ManagerId(VOID)
{
    return HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
}

VOID
QueueEvent(PCLIENT Client, ULONG Type, LONG X, LONG Y, ULONG Code, LONG Value)
{
    NT_SURFACE_EVENT Event = {Type, X, Y, Code, Value};
    ULONG Tail = (Client->Head + Client->Count) % ARRAYSIZE(Client->Events);
    ULONG Last = (Tail + ARRAYSIZE(Client->Events) - 1) % ARRAYSIZE(Client->Events);

    if (Client->Waiter.Header.MessageId)
    {
        Client->Waiter.Data.Event = Event;
        Client->Waiter.Status = STATUS_SUCCESS;
        NtReplyPort(Client->Port, &Client->Waiter.Header);
        Client->Waiter.Header.MessageId = 0;
        return;
    }

    if (Client->Count && (Type == NtSurfaceMotion || Type == NtSurfaceResize) && Client->Events[Last].Type == Type)
    {
        Client->Events[Last] = Event;
        return;
    }
    /* A stalled reader must not exhaust the session heap or retain stuck keys. */
    if (Client->Count == ARRAYSIZE(Client->Events))
    {
        Client->Head = 0;
        Client->Count = Tail = 1;
        RtlZeroMemory(&Client->Events[0], sizeof(Event));
        Client->Events[0].Type = NtSurfaceInputLost;
    }
    Client->Events[Tail] = Event;
    if (!Client->Count++ && Client->Signal)
        NtSetEvent(Client->Signal, NULL);
}

static PCLIENT
FindSurface(PCLIENT Source, ULONG Manager, ULONG WindowId)
{
    PLIST_ENTRY Entry;

    if (Manager != ManagerId())
        return NULL;
    for (Entry = Windows.Flink; Entry != &Windows; Entry = Entry->Flink)
    {
        PCLIENT Window = WindowFromLink(Entry);
        if (Window->WindowId == WindowId && Window->ProcessId == Source->ProcessId)
            return Window;
    }
    return NULL;
}

static NTSTATUS
ReadTitle(PCLIENT Source, PCLIENT Window, ULONG Bytes)
{
    PWSTR Title;
    NTSTATUS Status;

    if (Bytes > Source->View.ViewSize || Bytes > UNICODE_STRING_MAX_BYTES || Bytes % sizeof(WCHAR))
        return STATUS_INVALID_PARAMETER;
    if (!Bytes)
        return SetTitle(Window, NULL, 0);
    Title = RtlAllocateHeap(RtlGetProcessHeap(), 0, Bytes);
    if (!Title)
        return STATUS_NO_MEMORY;
    Status = NtReadVirtualMemory(NtCurrentProcess(), Source->View.ViewBase, Title, Bytes, NULL);
    if (NT_SUCCESS(Status))
        Status = SetTitle(Window, Title, Bytes);
    FreeMemory(Title);
    return Status;
}

static NTSTATUS
CreateSurface(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    ULONG Width = Message->Data.Create.Width, Height = Message->Data.Create.Height;
    PCLIENT Owner = NULL;
    NTSTATUS Status;

    if (!SurfaceValidSize(Width, Height) ||
        (Message->Operation != SurfaceCreateWindow &&
         (Width > MAXULONG / sizeof(ULONG) || (SIZE_T)Width * Height * sizeof(ULONG) > Client->View.ViewSize)))
        return STATUS_INVALID_PARAMETER;
    if (Message->Operation == SurfaceCreatePopup)
    {
        Owner = FindSurface(Client, Message->Data.Create.ManagerId, Message->Data.Create.OwnerId);
        if (!Owner)
            return STATUS_INVALID_HANDLE;
    }
    Status = ReadTitle(Client, Client, Message->Data.Create.TitleBytes);
    if (!NT_SUCCESS(Status))
        return Status;
    Client->Owner = Owner;
    CreateWindowState(Client, Width, Height);
    if (Message->Operation != SurfaceCreateWindow)
    {
        Client->Layout.Width = Width;
        Client->Layout.Height = Height;
        Client->Layout.Stride = Width * sizeof(ULONG);
        Client->Layout.Format = NtSurfaceXrgb8888;
    }
    Client->WindowId = ++LastWindowId;
    if (!Client->WindowId)
        Client->WindowId = ++LastWindowId;
    Message->Data.Submit.ManagerId = ManagerId();
    Message->Data.Submit.WindowId = Client->WindowId;
    return STATUS_SUCCESS;
}

static NTSTATUS
CopyRectangle(PCLIENT Source, PULONG Pixels, const NT_SURFACE_RECT *Damage)
{
    NT_SURFACE_LAYOUT *Layout = &Source->Layout;
    ULONG Width = Layout->Width, Stride = Layout->Stride;
    ULONG PixelSize = Layout->Format == NtSurfaceRgb565 ? 2 : 4;
    PUCHAR Src = Source->View.ViewBase;
    ULONG Row, X;

    if (!SurfaceValidDamage(Width, Layout->Height, Damage))
        return STATUS_INVALID_PARAMETER;
    Src += (SIZE_T)Damage->Y * Stride + Damage->X * PixelSize;
    Pixels += (SIZE_T)Damage->Y * Width + Damage->X;
    if (PixelSize == 4 && Damage->Width == Width && Stride == (SIZE_T)Width * 4)
        return NtReadVirtualMemory(NtCurrentProcess(), Src, Pixels, (SIZE_T)Stride * Damage->Height, NULL);

    for (Row = 0; Row < Damage->Height; ++Row)
    {
        PULONG Dest = Pixels + (SIZE_T)Row * Width;
        NTSTATUS Status = NtReadVirtualMemory(
            NtCurrentProcess(), Src + (SIZE_T)Row * Stride, Dest, (SIZE_T)Damage->Width * PixelSize, NULL);
        if (!NT_SUCCESS(Status))
            return Status;
        if (PixelSize == 2)
        {
            /* Expand from the right so that the source row fits in the destination. */
            for (X = Damage->Width; X--;)
            {
                PUCHAR Pair = (PUCHAR)Dest + X * 2;
                ULONG Word = Pair[0] | (Pair[1] << 8);
                ULONG Color = ((Word & 0xF800) << 8) | ((Word & 0x07E0) << 5) | ((Word & 31) << 3);
                Dest[X] = Color | ((Color >> 5) & 0x070007) | ((Color >> 6) & 0x000300);
            }
        }
    }
    return STATUS_SUCCESS;
}

/* Invert floor(output * source / extent) at both ends of a half-open interval. */
static LONG
DamageEdge(ULONG Pixel, ULONG Source, LONG Origin, LONG End)
{
    return Origin + (LONG)(((ULONGLONG)Pixel * (End - Origin) + Source - 1) / Source);
}

static NTSTATUS
Present(PCLIENT Client, PCLIENT Source, const NT_SURFACE_RECT *Damage, ULONG Count)
{
    NT_COMPOSE_IMAGE *Image = &Client->Frame.Image;
    ULONG Width = Source->Layout.Width, Height = Source->Layout.Height;
    NT_SURFACE_RECT Full = {0, 0, Width, Height};
    PULONG Pixels = Image->Pixels;
    BOOLEAN First = !Pixels;
    BOOLEAN Alpha = Source->Layout.Format == NtSurfaceArgb8888;
    RECT Rect, Dirty;
    NTSTATUS Status;
    ULONG Index;

    if (!Width)
        return STATUS_INVALID_PARAMETER;
    if (!Count)
    {
        Damage = &Full;
        Count = 1;
    }
    if (!Pixels || Image->Width != Width || Image->Height != Height || Client->Frame.Alpha != Alpha)
    {
        Pixels = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)Width * Height * sizeof(ULONG));
        if (!Pixels)
            return STATUS_NO_MEMORY;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        Status = CopyRectangle(Source, Pixels, &Damage[Index]);
        if (!NT_SUCCESS(Status))
        {
            if (Pixels != Image->Pixels)
                FreeMemory(Pixels);
            return Status;
        }
    }
    if (Pixels != Image->Pixels)
    {
        FreeMemory(Image->Pixels);
        Image->Pixels = Pixels;
        Image->Width = Image->Pitch = Width;
        Image->Height = Height;
        Client->Frame.Alpha = Alpha;
        /* A new image can also change the extent of the letterbox bars. */
        Count = 0;
    }
    if (!Count)
    {
        if (Visible(Client))
        {
            if (First)
                Activate(Client);
            Invalidate(First ? WindowBounds(Client) : Client->Rect);
        }
        return STATUS_SUCCESS;
    }
    if (!Visible(Client))
        return STATUS_SUCCESS;
    Rect = ImageRect(Client);
    for (Index = 0; Index < Count; ++Index, ++Damage)
    {
        Dirty.left = DamageEdge(Damage->X, Width, Rect.left, Rect.right);
        Dirty.top = DamageEdge(Damage->Y, Height, Rect.top, Rect.bottom);
        Dirty.right = DamageEdge(Damage->X + Damage->Width, Width, Rect.left, Rect.right);
        Dirty.bottom = DamageEdge(Damage->Y + Damage->Height, Height, Rect.top, Rect.bottom);
        Invalidate(Dirty);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
Snapshot(PCLIENT Source, NT_COMPOSE_LAYER *Layer)
{
    NT_SURFACE_RECT Full = {0, 0, Source->Layout.Width, Source->Layout.Height};
    NTSTATUS Status;
    PULONG Pixels;

    if (!Full.Width)
        return STATUS_INVALID_PARAMETER;
    Pixels = RtlAllocateHeap(RtlGetProcessHeap(), 0, (SIZE_T)Full.Width * Full.Height * sizeof(ULONG));
    if (!Pixels)
        return STATUS_NO_MEMORY;
    Status = CopyRectangle(Source, Pixels, &Full);
    if (!NT_SUCCESS(Status))
    {
        FreeMemory(Pixels);
        return Status;
    }
    FreeMemory(Layer->Image.Pixels);
    Layer->Image.Pixels = Pixels;
    Layer->Image.Width = Layer->Image.Pitch = Full.Width;
    Layer->Image.Height = Full.Height;
    Layer->Alpha = Source->Layout.Format == NtSurfaceArgb8888;
    return STATUS_SUCCESS;
}

static NTSTATUS
QueueDamage(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    ULONG Index = Message->Data.Region.Index;
    NT_SURFACE_RECT *Rect = &Message->Data.Region.Rect;

    if (!Index)
        Client->DamageCount = 0;
    if (Index != Client->DamageCount || !SurfaceValidDamage(Client->Layout.Width, Client->Layout.Height, Rect))
        return STATUS_INVALID_PARAMETER;
    if (Index == Client->Capacity)
    {
        ULONG Capacity = Index ? Index * 2 : 4;
        SIZE_T Bytes = (SIZE_T)Capacity * sizeof(*Rect);
        NT_SURFACE_RECT *Damage;

        if (Capacity <= Index || Bytes / sizeof(*Rect) != Capacity)
            return STATUS_NO_MEMORY;
        Damage = Client->Damage ? RtlReAllocateHeap(RtlGetProcessHeap(), 0, Client->Damage, Bytes)
                                : RtlAllocateHeap(RtlGetProcessHeap(), 0, Bytes);
        if (!Damage)
            return STATUS_NO_MEMORY;
        Client->Damage = Damage;
        Client->Capacity = Capacity;
    }
    Client->Damage[Client->DamageCount++] = *Rect;
    return STATUS_SUCCESS;
}

static NTSTATUS
SubmitBuffer(PCLIENT Buffer, PSURFACE_MESSAGE Message)
{
    PCLIENT Window;
    ULONG Count = Message->Data.Submit.Count;
    NTSTATUS Status;

    if (Message->Data.Submit.ManagerId != ManagerId())
        return STATUS_PORT_DISCONNECTED;
    Window = FindSurface(Buffer, Message->Data.Submit.ManagerId, Message->Data.Submit.WindowId);
    if (!Window)
        return STATUS_INVALID_HANDLE;
    if (Count && Count != Buffer->DamageCount)
        Status = NT_SUCCESS(Buffer->Result) ? STATUS_INVALID_PARAMETER : Buffer->Result;
    else
        Status = Present(Window, Buffer, Buffer->Damage, Count);
    if (Message->Operation == SurfaceSubmitNotify)
        QueueEvent(Window, NtSurfaceBufferReleased, 0, 0, Message->Data.Submit.Tag, Status);
    return Status;
}

static NTSTATUS
SetWindowMetadata(PCLIENT Source, PSURFACE_MESSAGE Message)
{
    PCLIENT Window = FindSurface(Source, Message->Data.Submit.ManagerId, Message->Data.Submit.WindowId);
    NTSTATUS Status;

    if (!Window)
        return STATUS_INVALID_HANDLE;
    if (Message->Operation == SurfaceSetTitle)
        Status = ReadTitle(Source, Window, Message->Data.Submit.Count);
    else
        Status = Snapshot(Source, &Window->Icon);
    if (NT_SUCCESS(Status))
        InvalidateCaption(Window);
    return Status;
}

static NTSTATUS
Dispatch(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    if (Message->Header.u1.s1.TotalLength != sizeof(*Message) ||
        Message->Header.u1.s1.DataLength != sizeof(*Message) - sizeof(PORT_MESSAGE))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (Message->Version != SURFACE_PROTOCOL_VERSION)
        return STATUS_REVISION_MISMATCH;
    if (Message->Operation == SurfaceGetOutput)
        return WindowCommand(NULL, Message);
    if (Message->Operation == SurfaceClearWallpaper || Message->Operation == SurfaceSetWallpaper)
    {
        if (Message->Operation == SurfaceClearWallpaper)
        {
            FreeMemory(Wallpaper.Image.Pixels);
            Wallpaper.Image.Pixels = NULL;
        }
        else
        {
            NTSTATUS Status = Snapshot(Client, &Wallpaper);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        Invalidate(Screen);
        return STATUS_SUCCESS;
    }
    if (Message->Operation == SurfaceSetTitle || Message->Operation == SurfaceSetIcon)
        return SetWindowMetadata(Client, Message);
    if (!Client->WindowId && !Client->Layout.Width)
    {
        if (Message->Operation == SurfaceCreate || Message->Operation == SurfaceCreateWindow ||
            Message->Operation == SurfaceCreatePopup)
            return CreateSurface(Client, Message);
        if (Message->Operation == SurfaceCreateBuffer)
        {
            NT_SURFACE_LAYOUT *Layout = &Message->Data.Layout;
            if (!SurfaceValidLayout(Layout) || (SIZE_T)Layout->Stride * Layout->Height > Client->View.ViewSize)
                return STATUS_INVALID_PARAMETER;
            Client->Layout = *Layout;
            return STATUS_SUCCESS;
        }
    }
    if (!Client->Link.Flink &&
        !(Client->Count && (Message->Operation == SurfacePollEvent || Message->Operation == SurfaceWaitEvent)))
        return Client->Layout.Width && Message->Operation == SurfaceWaitBuffer ? Client->Result : STATUS_INVALID_HANDLE;
    switch (Message->Operation)
    {
        case SurfaceGetWindowOutput:
        case SurfaceFullscreenOnOutput:
        case SurfaceWindowAction:
        case SurfaceGetPlacement:
        case SurfaceMoveResize:
            return WindowCommand(Client, Message);
        case SurfacePresent:
            return Present(Client, Client, &Message->Data.Damage, 1);
        case SurfaceWatchEvents:
            return SurfaceWatch(&Client->Signal, Client->Count, &Message->Data.Watch);
        case SurfacePollEvent:
        case SurfaceWaitEvent:
            if (Client->Count)
            {
                Message->Data.Event = Client->Events[Client->Head];
                Client->Head = (Client->Head + 1) % ARRAYSIZE(Client->Events);
                if (!--Client->Count && Client->Signal)
                    NtClearEvent(Client->Signal);
                return STATUS_SUCCESS;
            }
            if (Message->Operation == SurfacePollEvent)
                return STATUS_NO_MORE_ENTRIES;
            if (Client->Waiter.Header.MessageId)
                return STATUS_DEVICE_BUSY;
            Client->Waiter = *Message;
            return STATUS_PENDING;
        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static VOID
HandleMessage(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    HANDLE Port;
    NTSTATUS Status;

    if (Message->Header.u2.s2.Type == LPC_CONNECTION_REQUEST)
    {
        Message->Header.u1.s1.DataLength = 0;
        Message->Header.u1.s1.TotalLength = sizeof(PORT_MESSAGE);
        Client = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Client));
        if (!Client)
        {
            NtAcceptConnectPort(&Port, NULL, &Message->Header, FALSE, NULL, NULL);
            return;
        }
        Client->View.Length = sizeof(Client->View);
        Client->ProcessId = Message->Header.ClientId.UniqueProcess;
        Status = NtAcceptConnectPort(&Port, Client, &Message->Header, TRUE, NULL, &Client->View);
        if (NT_SUCCESS(Status))
        {
            Client->Port = Port;
            if (NT_SUCCESS(NtCompleteConnectPort(Port)))
                return;
            NtClose(Port);
        }
        FreeMemory(Client);
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_PORT_CLOSED)
    {
        if (Client->Link.Flink)
            DestroyWindowState(Client);
        FreeMemory(Client->Damage);
        if (Client->Signal)
            NtClose(Client->Signal);
        NtClose(Client->Port);
        FreeMemory(Client);
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_DATAGRAM && !Client->WindowId && Client->Layout.Width)
    {
        if (Message->Header.u1.s1.DataLength != sizeof(*Message) - sizeof(PORT_MESSAGE) ||
            Message->Version != SURFACE_PROTOCOL_VERSION)
            return;
        if (Message->Operation == SurfaceQueueDamage)
            Client->Result = QueueDamage(Client, Message);
        else if (Message->Operation == SurfaceSubmit || Message->Operation == SurfaceSubmitNotify)
        {
            Client->Result = SubmitBuffer(Client, Message);
            Client->DamageCount = 0;
        }
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_REQUEST)
    {
        Message->Status = Dispatch(Client, Message);
        if (Message->Status != STATUS_PENDING)
            NtReplyPort(Client->Port, &Message->Header);
    }
}

static NTSTATUS
Serve(HANDLE Listener)
{
    union
    {
        SURFACE_MESSAGE Message;
        UCHAR Bytes[LPC_MAX_MESSAGE_LENGTH];
    } Request;
    PVOID Context;
    PCLIENT Client;
    NTSTATUS Status;

    for (;;)
    {
        Status = NtReplyWaitReceivePort(Listener, &Context, NULL, &Request.Message.Header);
        if (!NT_SUCCESS(Status))
            return Status;
        Client = Context;
        if (Request.Message.Header.u2.s2.Type == LPC_REQUEST && Client &&
            Client->ProcessId == NtCurrentTeb()->ClientId.UniqueProcess)
        {
            if (!HandleInput(&Request.Message.Header))
                return STATUS_SUCCESS;
            NtReplyPort(Client->Port, &Request.Message.Header);
        }
        else
            HandleMessage(Client, &Request.Message);
        Status = PaintDesktop();
        if (!NT_SUCCESS(Status))
            return Status;
    }
}

static NTSTATUS
RunDesktop(VOID)
{
    HANDLE Directory, Listener, Ready;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    /* SMSS creates the session zero directory. Other sessions may need their own. */
    SurfacePortName(&Name, Buffer);
    Name.Length = (USHORT)((wcsrchr(Buffer, L'\\') - Buffer) * sizeof(WCHAR));
    InitializeObjectAttributes(&Attributes, &Name, OBJ_OPENIF | OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateDirectoryObject(&Directory, DIRECTORY_ALL_ACCESS, &Attributes);
    if (!NT_SUCCESS(Status))
        return Status;
    RtlInitUnicodeString(&Name, Buffer);
    Attributes.Attributes = 0;
    Status = NtCreatePort(&Listener, &Attributes, 0, sizeof(SURFACE_MESSAGE), 0);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Directory);
        return Status;
    }
    InitializeDesktop();
    Status = PaintDesktop();
    if (NT_SUCCESS(Status))
        Status = StartInput();
    if (NT_SUCCESS(Status))
    {
        RtlInitUnicodeString(&Name, L"ReactOS.Surface.Ready");
        InitializeObjectAttributes(&Attributes, &Name, OBJ_OPENIF, Directory, NULL);
        Status = NtCreateEvent(&Ready, EVENT_MODIFY_STATE, &Attributes, NotificationEvent, FALSE);
        if (NT_SUCCESS(Status))
        {
            Status = NtSetEvent(Ready, NULL);
            if (NT_SUCCESS(Status))
                Status = Serve(Listener);
            NtResetEvent(Ready, NULL);
            NtClose(Ready);
        }
    }
    NtClose(Listener);
    NtClose(Directory);
    return Status;
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    NTSTATUS Status = NtDisplayOpen(&Display);

    if (NT_SUCCESS(Status))
    {
        Status = RunDesktop();
        NtDisplayClose(&Display);
    }
    NtTerminateProcess(NtCurrentProcess(), Status);
}
