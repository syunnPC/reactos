/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native class device readers, keyboard focus and pointer capture
 */

#include "desktop.h"
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <reactos/libs/ntcon.h>
#include <ntddkbd.h>
#include <ntddmou.h>

typedef struct _INPUT_MESSAGE
{
    PORT_MESSAGE Header;
    BOOLEAN Mouse, Lost;
    union
    {
        KEYBOARD_INPUT_DATA Key;
        MOUSE_INPUT_DATA Pointer;
    } Data;
} INPUT_MESSAGE;

C_ASSERT(sizeof(INPUT_MESSAGE) <= sizeof(SURFACE_MESSAGE));

/* Synchronous requests put device input in the same queue as window commands.
 * Each reader can have at most one outstanding packet. */
static ULONG NTAPI
ReadDevice(PVOID Parameter)
{
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityIdentification, SECURITY_STATIC_TRACKING, TRUE};
    INPUT_MESSAGE Input = {0};
    ULONG Size = Parameter ? sizeof(MOUSE_INPUT_DATA) : sizeof(KEYBOARD_INPUT_DATA);
    HANDLE Port, Device;
    UNICODE_STRING Name;
    WCHAR Buffer[64];
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Offset = {0}, Retry;
    NTSTATUS Status;

    SurfacePortName(&Name, Buffer);
    Status = NtConnectPort(&Port, &Name, &Qos, NULL, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Input.Mouse = Parameter != NULL;
    Input.Header.u1.s1.TotalLength = sizeof(Input);
    Input.Header.u1.s1.DataLength = sizeof(Input) - sizeof(PORT_MESSAGE);
    RtlInitUnicodeString(&Name, Input.Mouse ? DD_MOUSE_DEVICE_NAME_U L"0" : DD_KEYBOARD_DEVICE_NAME_U L"0");
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Retry.QuadPart = -250 * 10000;
    for (;;)
    {
        Status = NtOpenFile(&Device, GENERIC_READ | SYNCHRONIZE, &Attributes, &Io,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
        if (NT_SUCCESS(Status))
        {
            do
            {
                Status = NtReadFile(Device, NULL, NULL, NULL, &Io, &Input.Data, Size, &Offset, NULL);
                Input.Lost = !NT_SUCCESS(Status) || Io.Information != Size;
                Input.Header.u2.ZeroInit = 0;
                Status = NtRequestWaitReplyPort(Port, &Input.Header, &Input.Header);
            } while (NT_SUCCESS(Status) && !Input.Lost);
            NtClose(Device);
            if (!NT_SUCCESS(Status))
                break;
        }
        NtDelayExecution(FALSE, &Retry);
    }
    NtClose(Port);
    return Status;
}

NTSTATUS
StartInput(VOID)
{
    NTSTATUS Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, ReadDevice, NULL, NULL, NULL);

    if (NT_SUCCESS(Status))
        Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, ReadDevice, UlongToPtr(1), NULL, NULL);
    return Status;
}

static BOOLEAN
Keyboard(PKEYBOARD_INPUT_DATA Input)
{
    static ULONG Alt, Ctrl;
    ULONG Side = (Input->Flags & KEY_E0) ? 2 : 1;
    BOOLEAN Down = !(Input->Flags & KEY_BREAK);
    ULONG Code = Input->MakeCode | (Side == 2 ? 0x100 : 0);
    WCHAR Key;
    BOOLEAN Text = NtConTranslateInput(Input, &Key);

    if (Input->MakeCode == KEYBOARD_OVERRUN_MAKE_CODE)
    {
        Alt = Ctrl = 0;
        if (Focus)
            QueueEvent(Focus, NtSurfaceInputLost, 0, 0, 0, 0);
        return TRUE;
    }
    if (Input->MakeCode == 0x38)
        Alt = Down ? Alt | Side : Alt & ~Side;
    if (Input->MakeCode == 0x1D)
        Ctrl = Down ? Ctrl | Side : Ctrl & ~Side;
    if (Alt && Ctrl && Code == 0x0E && Down)
        return FALSE;
    if (Alt && Code == 0x0F)
    {
        if (Down)
            CycleWindows();
    }
    else if (Alt && Code == 0x3E)
    {
        if (Down && Focus)
            QueueEvent(Focus, NtSurfaceCloseRequest, 0, 0, 0, 0);
    }
    else if (Focus)
    {
        QueueEvent(Focus, NtSurfaceKey, 0, 0, Code, Down);
        while (Text)
        {
            if (Key < NTCON_KEY_LEFT || Key > NTCON_KEY_DELETE)
                QueueEvent(Focus, NtSurfaceText, 0, 0, Key, 0);
            Text = NtConTranslateInput(NULL, &Key);
        }
    }
    return TRUE;
}

enum
{
    ClientArea = 0,
    LeftEdge = 1,
    RightEdge = 2,
    TopEdge = 4,
    BottomEdge = 8,
    TitleBar = 16,
    CloseButton,
    MaximizeButton,
    MinimizeButton
};

static PCLIENT Capture;
static ULONG Part, Held;
static POINT Start;
static RECT Original;

VOID
ReleaseCapture(PCLIENT Window)
{
    PCLIENT Current;

    for (Current = Capture; Current; Current = Current->Owner)
    {
        if (Window == Current)
        {
            Capture = NULL;
            Held = Part = 0;
            break;
        }
    }
}

static PCLIENT
WindowAtCursor(VOID)
{
    PLIST_ENTRY Entry;

    for (Entry = Windows.Blink; Entry != &Windows; Entry = Entry->Blink)
    {
        PCLIENT Window = WindowFromLink(Entry);
        RECT R = WindowBounds(Window);
        if (Visible(Window) && Cursor.x >= R.left && Cursor.x < R.right && Cursor.y >= R.top && Cursor.y < R.bottom)
            return Window;
    }
    return NULL;
}

static ULONG
HitTest(PCLIENT Window)
{
    RECT R = Window->Rect;
    ULONG Edges = 0;
    LONG Index;

    if (!HasFrame(Window))
        return ClientArea;
    if (Cursor.x < R.left)
        Edges |= LeftEdge;
    if (Cursor.x >= R.right)
        Edges |= RightEdge;
    if (Cursor.y < R.top - CAPTION)
        Edges |= TopEdge;
    if (Cursor.y >= R.bottom)
        Edges |= BottomEdge;
    if (Edges)
        return Edges;
    if (Cursor.y >= R.top)
        return ClientArea;
    Index = (R.right - 1 - Cursor.x) / BUTTON;
    if (Index < 3 && R.right - R.left >= (Index + 1) * BUTTON)
        return CloseButton + Index;
    return TitleBar;
}

static VOID
Drag(VOID)
{
    LONG Dx = Cursor.x - Start.x, Dy = Cursor.y - Start.y;
    RECT R = Original;

    if (Part == TitleBar)
    {
        LONG X = R.left + Dx, Y = max(BORDER + CAPTION, R.top + Dy);
        MoveResize(Capture, X, Y, R.right - R.left, R.bottom - R.top);
        return;
    }
    if (Part & LeftEdge)
        R.left = min(R.left + Dx, R.right - 3 * BUTTON);
    if (Part & RightEdge)
        R.right = max(R.right + Dx, R.left + 3 * BUTTON);
    if (Part & TopEdge)
        R.top = min(R.top + Dy, R.bottom - BUTTON);
    if (Part & BottomEdge)
        R.bottom = max(R.bottom + Dy, R.top + BUTTON);
    MoveResize(Capture, R.left, R.top, R.right - R.left, R.bottom - R.top);
}

static LONG
ImageCoordinate(LONG Point, LONG Origin, LONG Extent, ULONG Pixels)
{
    LONGLONG Offset = ((LONGLONG)Point - Origin) * Pixels;
    LONGLONG Coordinate = Offset < 0 ? (Offset - Extent + 1) / Extent : Offset / Extent;
    return (LONG)max((LONG)MINLONG, min(MAXLONG, Coordinate));
}

static VOID
PointerEvent(PCLIENT Window, ULONG Type, ULONG Code, LONG Value)
{
    RECT Rect = ImageRect(Window);
    LONG X = ImageCoordinate(Cursor.x, Rect.left, Rect.right - Rect.left, Window->Frame.Image.Width);
    LONG Y = ImageCoordinate(Cursor.y, Rect.top, Rect.bottom - Rect.top, Window->Frame.Image.Height);

    QueueEvent(Window, Type, X, Y, Code, Value);
}

static VOID
Button(ULONG Code, BOOLEAN Down)
{
    PCLIENT Window = Capture ? Capture : WindowAtCursor();
    ULONG Mask = 1 << Code;

    if (!Window)
        return;
    if (Down)
    {
        if (!Capture)
        {
            Activate(Window);
            Part = HitTest(Window);
            if (Part && Code != 1)
                return;
            Capture = Window;
            Start = Cursor;
            Original = Window->Rect;
        }
        Held |= Mask;
    }
    else if (!(Held & Mask))
        return;
    else
        Held &= ~Mask;

    if (Part == ClientArea)
        PointerEvent(Window, NtSurfaceButton, Code, Down);
    else if (!Down && Code == 1 && WindowAtCursor() == Window && Part == HitTest(Window))
    {
        if (Part == CloseButton)
            QueueEvent(Window, NtSurfaceCloseRequest, 0, 0, 0, 0);
        else if (Part == MaximizeButton)
            WindowAction(Window, Window->State == NtSurfaceMaximize ? NtSurfaceRestore : NtSurfaceMaximize);
        else if (Part == MinimizeButton)
            WindowAction(Window, NtSurfaceMinimize);
    }
    if (!Held)
        ReleaseCapture(Window);
}

static VOID
InvalidateCursor(VOID)
{
    RECT Rect = {Cursor.x, Cursor.y, Cursor.x + CURSOR_WIDTH, Cursor.y + CURSOR_HEIGHT};
    Invalidate(Rect);
}

static LONG
Position(LONG Current, LONG Delta, LONG Extent, BOOLEAN Absolute)
{
    LONGLONG Point = Absolute ? (LONGLONG)Delta * (Extent - 1) / 65535 : (LONGLONG)Current + Delta;
    return max(0, min(Extent - 1, Point));
}

static VOID
Mouse(PMOUSE_INPUT_DATA Input)
{
    static const ULONG Codes[] = {1, 3, 2};
    BOOLEAN Absolute = !!(Input->Flags & MOUSE_MOVE_ABSOLUTE);
    LONG X = Position(Cursor.x, Input->LastX, Screen.right, Absolute);
    LONG Y = Position(Cursor.y, Input->LastY, Screen.bottom, Absolute);
    ULONG Index;
    PCLIENT Window;

    if (Cursor.x != X || Cursor.y != Y)
    {
        InvalidateCursor();
        Cursor.x = X;
        Cursor.y = Y;
        InvalidateCursor();
        Window = Capture ? Capture : WindowAtCursor();
        if (Capture && Part)
        {
            if (Part <= TitleBar && (Held & (1 << 1)))
                Drag();
        }
        else if (Window && (Capture || HitTest(Window) == ClientArea))
            PointerEvent(Window, NtSurfaceMotion, 0, 0);
    }
    for (Index = 0; Index < ARRAYSIZE(Codes); ++Index)
    {
        if (Input->ButtonFlags & (MOUSE_LEFT_BUTTON_DOWN << (2 * Index)))
            Button(Codes[Index], TRUE);
        if (Input->ButtonFlags & (MOUSE_LEFT_BUTTON_UP << (2 * Index)))
            Button(Codes[Index], FALSE);
    }
    if (Input->ButtonFlags & MOUSE_WHEEL)
    {
        Window = Capture ? Capture : WindowAtCursor();
        if (Window && (Capture ? Part : HitTest(Window)) == ClientArea)
            PointerEvent(Window, NtSurfaceScroll, 0, (SHORT)Input->ButtonData);
    }
}

BOOLEAN
HandleInput(PPORT_MESSAGE Message)
{
    INPUT_MESSAGE *Input = (INPUT_MESSAGE *)Message;

    if (!Input->Mouse)
    {
        if (Input->Lost)
            Input->Data.Key.MakeCode = KEYBOARD_OVERRUN_MAKE_CODE;
        return Keyboard(&Input->Data.Key);
    }
    if (Input->Lost)
    {
        if (Capture)
        {
            QueueEvent(Capture, NtSurfaceInputLost, 0, 0, 0, 0);
            ReleaseCapture(Capture);
        }
    }
    else
        Mouse(&Input->Data.Pointer);
    return TRUE;
}
