/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Win32 presentation and input for native surfaces
 */

#include <ndk/lpcfuncs.h>
#include <ndk/obfuncs.h>
#include <reactos/subsys/surface.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>

#include <undocuser.h>

#include "window.h"
#include "output.h"

typedef struct _CLIENT
{
    HANDLE Port, Signal;
    REMOTE_PORT_VIEW View;
    HANDLE ProcessId;
    struct _CLIENT *Next;
    ULONG WindowId;
    HWND Window;
    WINDOW_STATE State;
    NT_SURFACE_LAYOUT Layout;
    FRAME Frame;
    BOOL GuestCursor, Captured, Popup;
    NT_SURFACE_RECT *Damage;
    ULONG DamageCount, Capacity;
    NTSTATUS Result;
    SURFACE_MESSAGE Waiter;
    ULONG Head, Count;
    NT_SURFACE_EVENT Events[128];
} CLIENT, *PCLIENT;

static const WCHAR SurfaceClass[] = L"NativeSurface";
static HWND Manager;
static HANDLE Listener;
static FRAME Wallpaper;
static PCLIENT Windows;
static ULONG LastWindowId;

static NTSTATUS
CopyRectangle(PCLIENT Source, PULONG Pixels, const NT_SURFACE_RECT *Damage);

PFRAME
FindFrame(HWND Window)
{
    PCLIENT Client;

    if (Window == Manager)
        return &Wallpaper;
    for (Client = Windows; Client; Client = Client->Next)
    {
        if (Client->Window == Window)
            return &Client->Frame;
    }
    return NULL;
}

static ULONG
DesktopColor(VOID)
{
    COLORREF Color = GetSysColor(COLOR_DESKTOP);
    return RGB(GetBValue(Color), GetGValue(Color), GetRValue(Color));
}

static VOID
InvalidateOverlays(HWND Source, const RECT *Damage)
{
    PCLIENT Client;

    for (Client = Windows; Client; Client = Client->Next)
    {
        RECT Rect;
        if (!Client->Window || Client->Window == Source || !Client->Frame.Alpha)
            continue;
        if (Damage)
        {
            Rect = *Damage;
            MapWindowPoints(Source, Client->Window, (PPOINT)&Rect, 2);
        }
        InvalidateRect(Client->Window, Damage ? &Rect : NULL, FALSE);
    }
}

static BOOL
PositionWallpaper(VOID)
{
    return SetWindowPos(
        Manager, HWND_BOTTOM, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static NTSTATUS
SetWallpaper(PCLIENT Client)
{
    PULONG Pixels = NULL;
    SIZE_T Bytes;

    if (Client)
    {
        NT_SURFACE_RECT Full = {0, 0, Client->Layout.Width, Client->Layout.Height};
        NTSTATUS Status;

        if (!Client->Layout.Width)
            return STATUS_INVALID_PARAMETER;
        Bytes = (SIZE_T)Client->Layout.Width * Client->Layout.Height * sizeof(ULONG);
        Pixels = HeapAlloc(GetProcessHeap(), 0, Bytes);
        if (!Pixels)
            return STATUS_NO_MEMORY;
        Status = CopyRectangle(Client, Pixels, &Full);
        if (!NT_SUCCESS(Status))
        {
            HeapFree(GetProcessHeap(), 0, Pixels);
            return Status;
        }
        if ((GetShellWindow() != Manager && !SetShellWindow(Manager)) || !PositionWallpaper())
        {
            HeapFree(GetProcessHeap(), 0, Pixels);
            return STATUS_UNSUCCESSFUL;
        }
        Wallpaper.Image.Width = Wallpaper.Image.Pitch = Client->Layout.Width;
        Wallpaper.Image.Height = Client->Layout.Height;
        Wallpaper.Fit = TRUE;
        Wallpaper.Alpha = Client->Layout.Format == NtSurfaceArgb8888;
    }
    else
        ShowWindow(Manager, SW_HIDE);

    if (Wallpaper.Image.Pixels)
        HeapFree(GetProcessHeap(), 0, Wallpaper.Image.Pixels);
    Wallpaper.Image.Pixels = Pixels;
    if (Pixels)
        InvalidateRect(Manager, NULL, FALSE);
    InvalidateOverlays(Manager, NULL);
    return STATUS_SUCCESS;
}

static VOID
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

static LONG
ImageCoordinate(LONG Point, LONG Origin, LONG Extent, ULONG Pixels)
{
    LONGLONG Offset = ((LONGLONG)Point - Origin) * Pixels;
    LONGLONG Coordinate = Offset < 0 ? (Offset - Extent + 1) / Extent : Offset / Extent;
    return (LONG)max((LONG)MINLONG, min(MAXLONG, Coordinate));
}

static LRESULT CALLBACK
SurfaceProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    PCLIENT Client = (PCLIENT)GetWindowLongPtrW(Window, GWLP_USERDATA);
    LONG X, Y;
    RECT Rect;
    POINT Point;
    ULONG Button;

    if (Message == WM_NCCREATE)
    {
        Client = ((LPCREATESTRUCTW)lParam)->lpCreateParams;
        SetWindowLongPtrW(Window, GWLP_USERDATA, (LONG_PTR)Client);
    }
    if (!Client)
        return DefWindowProcW(Window, Message, wParam, lParam);
    switch (Message)
    {
        case WM_PAINT:
            PaintFrame(Window, &Client->Frame, Client->Frame.Alpha ? DesktopColor() : 0);
            return 0;
        case WM_WINDOWPOSCHANGED:
            InvalidateOverlays(NULL, NULL);
            break;
        case WM_MOUSEACTIVATE:
            if (Client->Popup)
                return MA_NOACTIVATE;
            break;
        case WM_CLOSE:
            QueueEvent(Client, NtSurfaceCloseRequest, 0, 0, 0, 0);
            return 0;
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED)
                QueueEvent(Client, NtSurfaceResize, LOWORD(lParam), HIWORD(lParam), 0, 0);
            return 0;
        case WM_SETCURSOR:
            if (Client->GuestCursor && LOWORD(lParam) == HTCLIENT && GetFocus() == Window &&
                GetCursorPos(&Point) && ScreenToClient(Window, &Point))
            {
                GetFrameRect(Window, &Client->Frame, &Rect);
                if (PtInRect(&Rect, Point))
                {
                    SetCursor(NULL);
                    return TRUE;
                }
            }
            break;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            if (Client->Captured)
            {
                Client->Captured = FALSE;
                QueueEvent(Client, NtSurfaceInputLost, 0, 0, 0, 0);
            }
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            if (Message == WM_KILLFOCUS && Client->GuestCursor)
                SetCursor(LoadCursorW(NULL, IDC_ARROW));
            QueueEvent(Client, NtSurfaceFocus, 0, 0, 0, Message == WM_SETFOCUS);
            return 0;
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            QueueEvent(Client, NtSurfaceKey, 0, 0, HIWORD(lParam) & 0x1ff, !(HIWORD(lParam) & KF_UP));
            break;
        case WM_CHAR:
            QueueEvent(Client, NtSurfaceText, 0, 0, (WCHAR)wParam, 0);
            return 0;
        case WM_MOUSEMOVE:
        case WM_MOUSEWHEEL:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
            Point.x = (SHORT)LOWORD(lParam);
            Point.y = (SHORT)HIWORD(lParam);
            if (Message == WM_MOUSEWHEEL)
                ScreenToClient(Window, &Point);
            GetFrameRect(Window, &Client->Frame, &Rect);
            if (IsRectEmpty(&Rect))
                return 0;
            X = ImageCoordinate(Point.x, Rect.left, Rect.right - Rect.left, Client->Frame.Image.Width);
            Y = ImageCoordinate(Point.y, Rect.top, Rect.bottom - Rect.top, Client->Frame.Image.Height);
            if (Message == WM_MOUSEMOVE)
                QueueEvent(Client, NtSurfaceMotion, X, Y, 0, 0);
            else if (Message == WM_MOUSEWHEEL)
                QueueEvent(Client, NtSurfaceScroll, X, Y, 0, (SHORT)HIWORD(wParam));
            else
            {
                BOOL Down = Message == WM_LBUTTONDOWN || Message == WM_RBUTTONDOWN || Message == WM_MBUTTONDOWN;
                Button = Message <= WM_LBUTTONUP ? 1 : Message <= WM_RBUTTONUP ? 3 : 2;
                if (Down)
                {
                    SetCapture(Window);
                    Client->Captured = TRUE;
                }
                else if (!(wParam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)))
                {
                    Client->Captured = FALSE;
                    ReleaseCapture();
                }
                QueueEvent(Client, NtSurfaceButton, X, Y, Button, Down);
            }
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(Window, GWLP_USERDATA, 0);
            Client->Window = NULL;
            InvalidateOverlays(NULL, NULL);
            if (Client->WindowId)
                QueueEvent(Client, NtSurfaceCloseRequest, 0, 0, 0, 0);
            break;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static PCLIENT
FindSurface(PCLIENT Source, ULONG ManagerId, ULONG WindowId)
{
    PCLIENT Window;

    if (ManagerId == GetCurrentProcessId())
    {
        for (Window = Windows; Window; Window = Window->Next)
        {
            if (Window->Window && Window->WindowId == WindowId && Window->ProcessId == Source->ProcessId)
                return Window;
        }
    }
    return NULL;
}

static NTSTATUS
ReadTitle(PCLIENT Client, ULONG Bytes, PWSTR *Result)
{
    PWSTR Title;

    if (Bytes > Client->View.ViewSize || Bytes > UNICODE_STRING_MAX_BYTES || Bytes % sizeof(WCHAR))
        return STATUS_INVALID_PARAMETER;
    Title = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Bytes + sizeof(WCHAR));
    if (!Title)
        return STATUS_NO_MEMORY;
    if (Bytes && !ReadProcessMemory(GetCurrentProcess(), Client->View.ViewBase, Title, Bytes, NULL))
    {
        HeapFree(GetProcessHeap(), 0, Title);
        return STATUS_ACCESS_VIOLATION;
    }
    *Result = Title;
    return STATUS_SUCCESS;
}

static NTSTATUS
CreateSurface(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    ULONG Width = Message->Data.Create.Width, Height = Message->Data.Create.Height;
    DWORD Style = WS_OVERLAPPEDWINDOW;
    RECT Work, Rect = {0};
    PCLIENT Owner = NULL;
    NTSTATUS Status;
    PWSTR Title;

    if (!SurfaceValidSize(Width, Height) ||
        (Message->Operation != SurfaceCreateWindow &&
         (Width > MAXULONG / sizeof(ULONG) || (SIZE_T)Width * Height * sizeof(ULONG) > Client->View.ViewSize)))
        return STATUS_INVALID_PARAMETER;
    if (Message->Operation == SurfaceCreatePopup)
    {
        Owner = FindSurface(Client, Message->Data.Create.ManagerId, Message->Data.Create.OwnerId);
        if (!Owner)
            return STATUS_INVALID_HANDLE;
        Style = WS_POPUP;
    }
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &Work, 0) || !AdjustWindowRect(&Rect, Style, FALSE))
        return STATUS_UNSUCCESSFUL;
    Status = ReadTitle(Client, Message->Data.Create.TitleBytes, &Title);
    if (!NT_SUCCESS(Status))
        return Status;
    Client->Frame.Image.Width = Client->Frame.Image.Pitch = Width;
    Client->Frame.Image.Height = Height;
    Client->Popup = Owner != NULL;
    Client->Window = CreateWindowExW(
        Owner ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : WS_EX_APPWINDOW, SurfaceClass, Title, Style, CW_USEDEFAULT, CW_USEDEFAULT,
        min(Width + Rect.right - Rect.left, (ULONG)(Work.right - Work.left)),
        min(Height + Rect.bottom - Rect.top, (ULONG)(Work.bottom - Work.top)), Owner ? Owner->Window : NULL, NULL,
        GetModuleHandleW(NULL), Client);
    HeapFree(GetProcessHeap(), 0, Title);
    if (!Client->Window)
        return STATUS_UNSUCCESSFUL;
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
    Client->Next = Windows;
    Windows = Client;
    Message->Data.Submit.ManagerId = GetCurrentProcessId();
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
        return ReadProcessMemory(GetCurrentProcess(), Src, Pixels, (SIZE_T)Stride * Damage->Height, NULL)
                   ? STATUS_SUCCESS
                   : STATUS_ACCESS_VIOLATION;

    for (Row = 0; Row < Damage->Height; ++Row)
    {
        PULONG Dest = Pixels + (SIZE_T)Row * Width;
        if (!ReadProcessMemory(GetCurrentProcess(), Src + (SIZE_T)Row * Stride, Dest, Damage->Width * PixelSize, NULL))
            return STATUS_ACCESS_VIOLATION;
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
        Pixels = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)Width * Height * sizeof(ULONG));
        if (!Pixels)
            return STATUS_NO_MEMORY;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        Status = CopyRectangle(Source, Pixels, &Damage[Index]);
        if (!NT_SUCCESS(Status))
        {
            if (Pixels != Image->Pixels)
                HeapFree(GetProcessHeap(), 0, Pixels);
            return Status;
        }
    }
    if (Pixels != Image->Pixels)
    {
        if (Image->Pixels)
            HeapFree(GetProcessHeap(), 0, Image->Pixels);
        Image->Pixels = Pixels;
        Image->Width = Image->Pitch = Width;
        Image->Height = Height;
        Client->Frame.Alpha = Alpha;
        /* A new image can also change the extent of the letterbox bars. */
        Count = 0;
    }
    if (!IsWindowVisible(Client->Window))
    {
        HWND Foreground = GetForegroundWindow();

        ShowWindow(Client->Window, Client->Popup ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (!Client->Popup && (!Foreground || Foreground == Manager || Foreground == GetDesktopWindow()))
            SetForegroundWindow(Client->Window);
    }
    if (!Count)
    {
        GetClientRect(Client->Window, &Rect);
        InvalidateRect(Client->Window, NULL, FALSE);
        InvalidateOverlays(Client->Window, &Rect);
        return STATUS_SUCCESS;
    }
    GetFrameRect(Client->Window, &Client->Frame, &Rect);
    for (Index = 0; Index < Count; ++Index, ++Damage)
    {
        Dirty.left = DamageEdge(Damage->X, Width, Rect.left, Rect.right);
        Dirty.top = DamageEdge(Damage->Y, Height, Rect.top, Rect.bottom);
        Dirty.right = DamageEdge(Damage->X + Damage->Width, Width, Rect.left, Rect.right);
        Dirty.bottom = DamageEdge(Damage->Y + Damage->Height, Height, Rect.top, Rect.bottom);
        if (IsRectEmpty(&Dirty))
            continue;
        InvalidateRect(Client->Window, &Dirty, FALSE);
        InvalidateOverlays(Client->Window, &Dirty);
    }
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
        Damage = Client->Damage ? HeapReAlloc(GetProcessHeap(), 0, Client->Damage, Bytes)
                                : HeapAlloc(GetProcessHeap(), 0, Bytes);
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

    if (Message->Data.Submit.ManagerId != GetCurrentProcessId())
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
    PWSTR Title;
    PULONG Icon;
    NT_SURFACE_RECT Full = {0, 0, Source->Layout.Width, Source->Layout.Height};

    if (!Window)
        return STATUS_INVALID_HANDLE;
    if (Message->Operation == SurfaceSetTitle)
    {
        Status = ReadTitle(Source, Message->Data.Submit.Count, &Title);
        if (!NT_SUCCESS(Status))
            return Status;
        if (!SetWindowTextW(Window->Window, Title))
            Status = STATUS_UNSUCCESSFUL;
        HeapFree(GetProcessHeap(), 0, Title);
        return Status;
    }
    if (!Full.Width)
        return STATUS_INVALID_PARAMETER;
    Icon = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)Full.Width * Full.Height * sizeof(ULONG));
    if (!Icon)
        return STATUS_NO_MEMORY;
    Status = CopyRectangle(Source, Icon, &Full);
    if (NT_SUCCESS(Status))
        Status = SetSurfaceIcon(Window->Window, &Window->State, &Source->Layout, Icon);
    HeapFree(GetProcessHeap(), 0, Icon);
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
        return OutputCommand(NULL, NULL, Message);
    if (Message->Operation == SurfaceClearWallpaper)
        return SetWallpaper(NULL);
    if (Message->Operation == SurfaceSetWallpaper)
        return SetWallpaper(Client);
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
    if (!Client->Window &&
        !(Client->Count && (Message->Operation == SurfacePollEvent || Message->Operation == SurfaceWaitEvent)))
        return Client->Layout.Width && Message->Operation == SurfaceWaitBuffer ? Client->Result : STATUS_INVALID_HANDLE;
    switch (Message->Operation)
    {
        case SurfaceGetWindowOutput:
        case SurfaceFullscreenOnOutput:
            return OutputCommand(Client->Window, &Client->State, Message);
        case SurfaceWindowAction:
            if (Message->Data.Placement.State >= NtSurfaceBeginMove &&
                Message->Data.Placement.State <= NtSurfaceSizeBottomRight)
            {
                ULONG Action = Message->Data.Placement.State;
                WPARAM Command = Action == NtSurfaceBeginMove ? SC_MOVE | HTCAPTION
                                                              : SC_SIZE | (Action - NtSurfaceSizeLeft + WMSZ_LEFT);
                if (GetCapture() != Client->Window)
                    return STATUS_INVALID_DEVICE_STATE;
                ReleaseCapture();
                /* Do not enter the modal move loop while the client is waiting on LPC. */
                return PostMessageW(Client->Window, WM_SYSCOMMAND, Command, GetMessagePos())
                           ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
            }
            if (Message->Data.Placement.State == NtSurfaceGuestCursor ||
                Message->Data.Placement.State == NtSurfaceHostCursor)
            {
                Client->GuestCursor = Message->Data.Placement.State == NtSurfaceGuestCursor;
                return STATUS_SUCCESS;
            }
            if (Message->Data.Placement.State == NtSurfaceFit || Message->Data.Placement.State == NtSurfaceStretch)
            {
                Client->Frame.Fit = Message->Data.Placement.State == NtSurfaceFit;
                InvalidateRect(Client->Window, NULL, FALSE);
                InvalidateOverlays(Client->Window, NULL);
                return STATUS_SUCCESS;
            }
            /* Fall through */
        case SurfaceGetPlacement:
        case SurfaceMoveResize:
            return WindowCommand(Client->Window, &Client->State, Message);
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
        Client = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Client));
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
        HeapFree(GetProcessHeap(), 0, Client);
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_PORT_CLOSED)
    {
        if (Client->WindowId)
        {
            PCLIENT *Link = &Windows;
            while (*Link && *Link != Client)
                Link = &(*Link)->Next;
            if (*Link)
                *Link = Client->Next;
            Client->WindowId = 0;
        }
        if (Client->Window)
            DestroyWindow(Client->Window);
        if (Client->State.Icon)
            DestroyIcon(Client->State.Icon);
        if (Client->Damage)
            HeapFree(GetProcessHeap(), 0, Client->Damage);
        if (Client->Frame.Image.Pixels)
            HeapFree(GetProcessHeap(), 0, Client->Frame.Image.Pixels);
        if (Client->Signal)
            NtClose(Client->Signal);
        NtClose(Client->Port);
        HeapFree(GetProcessHeap(), 0, Client);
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

/* SendMessage marshals work to the desktop thread, including during modal move/size loops. */
typedef struct _REQUEST
{
    PVOID Context;
    union
    {
        SURFACE_MESSAGE Message;
        UCHAR Buffer[LPC_MAX_MESSAGE_LENGTH];
    } Data;
} REQUEST;

static PVOID volatile Pending;

static DWORD WINAPI
ReceiveRequests(PVOID Parameter)
{
    REQUEST Request;
    NTSTATUS Status;

    for (;;)
    {
        Status = NtReplyWaitReceivePort(Listener, &Request.Context, NULL, &Request.Data.Message.Header);
        if (!NT_SUCCESS(Status))
            return Status;
        InterlockedExchangePointer(&Pending, &Request);
        SendMessageW(Manager, WM_APP, 0, 0);
    }
}

static LRESULT CALLBACK
ManagerProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    if (Message == WM_CLOSE)
        return 0;
    if (Message == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (Message == WM_DISPLAYCHANGE)
    {
        PCLIENT Client;
        if (Wallpaper.Image.Pixels)
            PositionWallpaper();
        for (Client = Windows; Client; Client = Client->Next)
        {
            if (!Client->Window)
                continue;
            if (Client->State.Saved.length)
                UpdateFullscreen(Client->Window);
            QueueEvent(Client, NtSurfaceOutputsChanged, 0, 0, 0, 0);
        }
        InvalidateOverlays(NULL, NULL);
    }
    if (Message == WM_PAINT)
    {
        PaintFrame(Window, &Wallpaper, DesktopColor());
        return 0;
    }
    if (Message == WM_APP)
    {
        REQUEST *Request = InterlockedExchangePointer(&Pending, NULL);
        if (Request)
        {
            SURFACE_MESSAGE Copy = Request->Data.Message;
            HandleMessage(Request->Context, &Copy);
        }
        return 0;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static BOOL
StartSurfaceManager(PHANDLE Thread)
{
    WNDCLASSW Class = {0};
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Buffer[64];
    UNICODE_STRING Name;

    /* A change to either dimension changes the mapping of every pixel. */
    Class.style = CS_HREDRAW | CS_VREDRAW;
    Class.lpfnWndProc = SurfaceProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    Class.lpszClassName = SurfaceClass;
    if (!RegisterClassW(&Class))
        return FALSE;
    Class.lpfnWndProc = ManagerProc;
    Class.lpszClassName = L"NativeSurfaceManager";
    if (!RegisterClassW(&Class))
        return FALSE;
    Manager = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, Class.lpszClassName, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL,
        Class.hInstance, NULL);
    if (!Manager)
        return FALSE;
    SurfacePortName(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    if (!NT_SUCCESS(NtCreatePort(&Listener, &Attributes, 0, sizeof(SURFACE_MESSAGE), 0)))
        return FALSE;
    *Thread = CreateThread(NULL, 0, ReceiveRequests, NULL, 0, NULL);
    if (!*Thread)
    {
        NtClose(Listener);
        return FALSE;
    }
    return TRUE;
}

VOID WINAPI
SurfaceMain(VOID)
{
    HANDLE Thread, Ready;
    DWORD Code;
    MSG Message;

    if (!StartSurfaceManager(&Thread))
        ExitProcess(ERROR_SERVICE_NOT_ACTIVE);
    Ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"ReactOS.Surface.Ready");
    if (Ready)
    {
        SetEvent(Ready);
        CloseHandle(Ready);
    }
    while (MsgWaitForMultipleObjects(1, &Thread, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            if (Message.message == WM_QUIT)
                ExitProcess(Message.wParam);
            TranslateMessage(&Message);
            DispatchMessageW(&Message);
        }
    }
    if (!GetExitCodeThread(Thread, &Code))
        Code = GetLastError();
    ExitProcess(Code);
}
