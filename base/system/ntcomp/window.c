/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Window placement, ownership, stacking and keyboard focus
 */

#include "desktop.h"

RTL_STATIC_LIST_HEAD(Windows);
PCLIENT Focus;

BOOLEAN
Visible(PCLIENT Window)
{
    if (!Window->Frame.Image.Pixels)
        return FALSE;
    for (; Window; Window = Window->Owner)
    {
        if (Window->Minimized)
            return FALSE;
    }
    return TRUE;
}

RECT
WindowBounds(PCLIENT Window)
{
    RECT Rect = Window->Rect;

    if (HasFrame(Window))
    {
        Rect.left -= BORDER;
        Rect.top -= BORDER + CAPTION;
        Rect.right += BORDER;
        Rect.bottom += BORDER;
    }
    return Rect;
}

static BOOLEAN
OwnedBy(PCLIENT Window, PCLIENT Owner)
{
    for (; Window; Window = Window->Owner)
    {
        if (Window == Owner)
            return TRUE;
    }
    return FALSE;
}

/* Each owner is followed by its popups, including their descendants. */
static PLIST_ENTRY
LastPopup(PCLIENT Window)
{
    PLIST_ENTRY Entry = &Window->Link;

    while (Entry->Flink != &Windows && OwnedBy(WindowFromLink(Entry->Flink), Window))
        Entry = Entry->Flink;
    return Entry;
}

static VOID
InvalidateGroup(PCLIENT Window)
{
    PLIST_ENTRY Entry = &Window->Link, End = LastPopup(Window)->Flink;

    for (; Entry != End; Entry = Entry->Flink)
    {
        PCLIENT Current = WindowFromLink(Entry);
        if (Visible(Current))
            Invalidate(WindowBounds(Current));
    }
}

static VOID
Stack(PCLIENT Window, BOOLEAN Raise)
{
    PLIST_ENTRY First = &Window->Link, Last = LastPopup(Window), After;

    if (Raise)
        After = Window->Owner ? LastPopup(Window->Owner) : Windows.Blink;
    else
        After = Window->Owner ? &Window->Owner->Link : &Windows;

    if (After == Last || After == First->Blink)
        return;
    InvalidateGroup(Window);
    First->Blink->Flink = Last->Flink;
    Last->Flink->Blink = First->Blink;
    Last->Flink = After->Flink;
    First->Blink = After;
    After->Flink->Blink = Last;
    After->Flink = First;
}

static VOID
SetFocus(PCLIENT Window)
{
    if (Window == Focus)
        return;
    if (Focus)
    {
        InvalidateCaption(Focus);
        QueueEvent(Focus, NtSurfaceFocus, 0, 0, 0, FALSE);
    }
    Focus = Window;
    if (Window)
    {
        InvalidateCaption(Window);
        QueueEvent(Window, NtSurfaceFocus, 0, 0, 0, TRUE);
    }
}

static VOID
FocusTop(VOID)
{
    PLIST_ENTRY Entry;

    for (Entry = Windows.Blink; Entry != &Windows; Entry = Entry->Blink)
    {
        if (Visible(WindowFromLink(Entry)))
        {
            SetFocus(WindowFromLink(Entry));
            return;
        }
    }
    SetFocus(NULL);
}

VOID
Activate(PCLIENT Window)
{
    PCLIENT Current;

    for (Current = Window; Current; Current = Current->Owner)
    {
        if (Current->Minimized)
        {
            Current->Minimized = FALSE;
            InvalidateGroup(Current);
        }
        Stack(Current, TRUE);
    }
    if (Visible(Window))
        SetFocus(Window);
}

VOID
CycleWindows(VOID)
{
    PLIST_ENTRY Entry;
    PCLIENT Current = Focus, First = NULL, Next = NULL;

    while (Current && Current->Owner)
        Current = Current->Owner;
    /* Use creation order so that raising a window does not change the cycle. */
    for (Entry = Windows.Flink; Entry != &Windows; Entry = Entry->Flink)
    {
        PCLIENT Window = WindowFromLink(Entry);
        if (Window->Owner || !Window->Frame.Image.Pixels)
            continue;
        if (!First || Window->WindowId < First->WindowId)
            First = Window;
        if (Current && Window->WindowId > Current->WindowId && (!Next || Window->WindowId < Next->WindowId))
            Next = Window;
    }
    if (First)
        Activate(Next ? Next : First);
}

static VOID
Place(PCLIENT Window, RECT Rect)
{
    LONG Width = Rect.right - Rect.left, Height = Rect.bottom - Rect.top;

    if (Width != Window->Rect.right - Window->Rect.left || Height != Window->Rect.bottom - Window->Rect.top)
        QueueEvent(Window, NtSurfaceResize, Width, Height, 0, 0);
    Window->Rect = Rect;
    if (Window->State == NtSurfaceRestore)
        Window->Normal = Rect;
    if (Visible(Window))
        Invalidate(WindowBounds(Window));
}

static RECT
WorkArea(PCLIENT Window)
{
    RECT Rect = Screen;

    if (HasFrame(Window))
    {
        Rect.left += BORDER;
        Rect.top += BORDER + CAPTION;
        Rect.right -= BORDER;
        Rect.bottom -= BORDER;
    }
    return Rect;
}

VOID
CreateWindowState(PCLIENT Window, ULONG Width, ULONG Height)
{
    static ULONG Cascade;
    LONG X, Y, W, H, Offset = (Cascade++ % 8) * CAPTION;
    RECT Work;

    Window->State = NtSurfaceRestore;
    Window->Framed = !Window->Owner;
    Window->Frame.Image.Width = Window->Frame.Image.Pitch = Width;
    Window->Frame.Image.Height = Height;
    Work = WorkArea(Window);
    W = min((LONG)Width, Work.right - Work.left);
    H = min((LONG)Height, Work.bottom - Work.top);
    X = min(Work.right - W, Work.left + CAPTION + Offset);
    Y = min(Work.bottom - H, Work.top + CAPTION + Offset);
    if (Window->Owner)
    {
        X = Window->Owner->Rect.left;
        Y = Window->Owner->Rect.top;
        InsertHeadList(LastPopup(Window->Owner), &Window->Link);
    }
    else
        InsertTailList(&Windows, &Window->Link);
    MoveResize(Window, X, Y, W, H);
}

VOID
DestroyWindowState(PCLIENT Window)
{
    PLIST_ENTRY Entry = LastPopup(Window);

    /* Remove children first. Their ports stay alive to drain close events. */
    for (;;)
    {
        PCLIENT Current = WindowFromLink(Entry);
        Entry = Entry->Blink;
        if (Visible(Current))
            Invalidate(WindowBounds(Current));
        if (Focus == Current)
            SetFocus(NULL);
        ReleaseCapture(Current);
        RemoveEntryList(&Current->Link);
        Current->Link.Flink = NULL;
        Current->Owner = NULL;
        FreeMemory(Current->Frame.Image.Pixels);
        FreeMemory(Current->Icon.Image.Pixels);
        FreeMemory(Current->Title.Pixels);
        if (Current == Window)
            break;
        QueueEvent(Current, NtSurfaceCloseRequest, 0, 0, 0, 0);
    }
    if (!Focus)
        FocusTop();
}

NTSTATUS
MoveResize(PCLIENT Window, LONG X, LONG Y, ULONG Width, ULONG Height)
{
    RECT Rect;

    if (Window->State != NtSurfaceRestore || Window->Minimized)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Width || !Height || Width > MAXLONG || Height > MAXLONG ||
        (LONGLONG)X + Width + BORDER > MAXLONG || (LONGLONG)Y + Height + BORDER > MAXLONG ||
        X < (LONG)MINLONG + BORDER || Y < (LONG)MINLONG + BORDER + CAPTION)
        return STATUS_INVALID_PARAMETER;
    if (Visible(Window))
        Invalidate(WindowBounds(Window));
    Rect.left = X;
    Rect.top = Y;
    Rect.right = X + Width;
    Rect.bottom = Y + Height;
    Place(Window, Rect);
    return STATUS_SUCCESS;
}

NTSTATUS
WindowAction(PCLIENT Window, ULONG Action)
{
    switch (Action)
    {
        case NtSurfaceActivate:
            Activate(Window);
            break;
        case NtSurfaceRaise:
        case NtSurfaceLower:
            Stack(Window, Action == NtSurfaceRaise);
            break;
        case NtSurfaceGuestCursor:
        case NtSurfaceHostCursor:
            Window->GuestCursor = Action == NtSurfaceGuestCursor;
            Invalidate(Window->Rect);
            break;
        case NtSurfaceFit:
        case NtSurfaceStretch:
            Window->Fit = Action == NtSurfaceFit;
            if (Visible(Window))
                Invalidate(Window->Rect);
            break;
        case NtSurfaceHideFrame:
        case NtSurfaceShowFrame:
            if (Window->State == NtSurfaceFullscreen)
                return STATUS_INVALID_DEVICE_STATE;
            if (Visible(Window))
                Invalidate(WindowBounds(Window));
            Window->Framed = !Window->Owner && Action == NtSurfaceShowFrame;
            Place(Window, Window->State == NtSurfaceMaximize ? WorkArea(Window) : Window->Normal);
            break;
        case NtSurfaceMinimize:
            InvalidateGroup(Window);
            Window->Minimized = TRUE;
            if (OwnedBy(Focus, Window))
                FocusTop();
            ReleaseCapture(Window);
            break;
        case NtSurfaceFullscreen:
        case NtSurfaceRestore:
        case NtSurfaceMaximize:
            if (Visible(Window))
                Invalidate(WindowBounds(Window));
            if (Action == NtSurfaceFullscreen && Window->State != NtSurfaceFullscreen)
                Window->BeforeFullscreen = Window->State;
            if (Action == NtSurfaceRestore)
            {
                if (Window->Minimized)
                    Action = Window->State;
                else if (Window->State == NtSurfaceFullscreen)
                    Action = Window->BeforeFullscreen;
            }
            Window->State = Action;
            Place(Window, Action == NtSurfaceRestore ? Window->Normal : WorkArea(Window));
            Activate(Window);
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
WindowCommand(PCLIENT Window, PSURFACE_MESSAGE Message)
{
    NT_SURFACE_PLACEMENT *Placement = &Message->Data.Placement;
    NT_SURFACE_OUTPUT *Output = &Message->Data.Output;

    switch (Message->Operation)
    {
        case SurfaceGetOutput:
        case SurfaceFullscreenOnOutput:
            if (Message->Data.OutputIndex)
                return STATUS_NO_MORE_ENTRIES;
            if (Window)
                return WindowAction(Window, NtSurfaceFullscreen);
            Output->X = Output->Y = 0;
            Output->Width = Screen.right;
            Output->Height = Screen.bottom;
            Output->Primary = TRUE;
            return STATUS_SUCCESS;
        case SurfaceGetWindowOutput:
            Message->Data.OutputIndex = 0;
            return STATUS_SUCCESS;
        case SurfaceGetPlacement:
            Placement->X = Window->Rect.left;
            Placement->Y = Window->Rect.top;
            Placement->Width = Window->Rect.right - Window->Rect.left;
            Placement->Height = Window->Rect.bottom - Window->Rect.top;
            Placement->State = Window->Minimized ? NtSurfaceMinimize : Window->State;
            return STATUS_SUCCESS;
        case SurfaceMoveResize:
            return MoveResize(Window, Placement->X, Placement->Y, Placement->Width, Placement->Height);
        default:
            return WindowAction(Window, Placement->State);
    }
}
