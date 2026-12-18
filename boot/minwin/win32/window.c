/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Map native window requests to the interactive desktop
 */

#include <reactos/subsys/surface.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>

#include "window.h"

static NTSTATUS
MoveResize(HWND Window, NT_SURFACE_PLACEMENT *Placement)
{
    RECT Border = {0};
    LONGLONG Left, Top, Width, Height;

    if (!Placement->Width || !Placement->Height ||
        !AdjustWindowRectEx(&Border, GetWindowLongW(Window, GWL_STYLE), FALSE, GetWindowLongW(Window, GWL_EXSTYLE)))
        return STATUS_INVALID_PARAMETER;
    Left = (LONGLONG)Placement->X + Border.left;
    Top = (LONGLONG)Placement->Y + Border.top;
    Width = (LONGLONG)Placement->Width + Border.right - Border.left;
    Height = (LONGLONG)Placement->Height + Border.bottom - Border.top;
    if (Left < (LONG)MINLONG || Top < (LONG)MINLONG || Width > MAXLONG || Height > MAXLONG || Left + Width > MAXLONG ||
        Top + Height > MAXLONG)
        return STATUS_INVALID_PARAMETER;
    return SetWindowPos(Window, NULL, (LONG)Left, (LONG)Top, (LONG)Width, (LONG)Height, SWP_NOACTIVATE | SWP_NOZORDER)
               ? STATUS_SUCCESS
               : STATUS_UNSUCCESSFUL;
}

static BOOL
LeaveFullscreen(HWND Window, PWINDOW_STATE State)
{
    if (!State->Saved.length)
        return TRUE;
    SetWindowLongW(Window, GWL_STYLE, State->Style);
    if (!SetWindowPlacement(Window, &State->Saved))
        return FALSE;
    State->Saved.length = 0;
    return SetWindowPos(
        Window, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static NTSTATUS
Fullscreen(HWND Window, PWINDOW_STATE State, const RECT *Rect)
{
    WINDOWPLACEMENT Placement = {sizeof(Placement)};

    if (!State->Saved.length)
    {
        if (!GetWindowPlacement(Window, &Placement))
            return STATUS_UNSUCCESSFUL;
        State->Saved = Placement;
        State->Style = GetWindowLongW(Window, GWL_STYLE);
    }
    if (IsZoomed(Window) || IsIconic(Window))
        ShowWindow(Window, SW_RESTORE);
    SetWindowLongW(Window, GWL_STYLE, (GetWindowLongW(Window, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
    if (SetWindowPos(
            Window, HWND_TOP, Rect->left, Rect->top, Rect->right - Rect->left, Rect->bottom - Rect->top,
            SWP_FRAMECHANGED | SWP_SHOWWINDOW))
        return STATUS_SUCCESS;
    LeaveFullscreen(Window, State);
    return STATUS_UNSUCCESSFUL;
}

VOID
UpdateFullscreen(HWND Window)
{
    MONITORINFO Info = {sizeof(Info)};
    RECT *Rect = &Info.rcMonitor;

    if (!IsIconic(Window) && GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Info))
        SetWindowPos(
            Window, NULL, Rect->left, Rect->top, Rect->right - Rect->left, Rect->bottom - Rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
}

typedef struct _OUTPUT_QUERY
{
    HMONITOR Target;
    ULONG Index, Current;
    HMONITOR Found;
} OUTPUT_QUERY;

static BOOL CALLBACK
FindOutput(HMONITOR Monitor, HDC Dc, PRECT Rect, LPARAM Parameter)
{
    OUTPUT_QUERY *Query = (OUTPUT_QUERY *)Parameter;

    if (Query->Target ? Monitor == Query->Target : Query->Current == Query->Index)
    {
        Query->Found = Monitor;
        return FALSE;
    }
    ++Query->Current;
    return TRUE;
}

NTSTATUS
OutputCommand(HWND Window, PWINDOW_STATE State, PSURFACE_MESSAGE Message)
{
    OUTPUT_QUERY Query = {0};
    MONITORINFO Info = {sizeof(Info)};
    NT_SURFACE_OUTPUT *Output = &Message->Data.Output;

    if (Message->Operation == SurfaceGetWindowOutput)
    {
        Query.Target = MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST);
        if (!Query.Target)
            return STATUS_NO_SUCH_DEVICE;
    }
    else
        Query.Index = Message->Data.OutputIndex;
    if (EnumDisplayMonitors(NULL, NULL, FindOutput, (LPARAM)&Query))
        return STATUS_NO_MORE_ENTRIES;
    if (!Query.Found)
        return STATUS_UNSUCCESSFUL;
    if (Message->Operation == SurfaceGetWindowOutput)
    {
        Message->Data.OutputIndex = Query.Current;
        return STATUS_SUCCESS;
    }
    if (!GetMonitorInfoW(Query.Found, &Info))
        return STATUS_NO_SUCH_DEVICE;
    if (Message->Operation == SurfaceFullscreenOnOutput)
        return Fullscreen(Window, State, &Info.rcMonitor);
    Output->X = Info.rcMonitor.left;
    Output->Y = Info.rcMonitor.top;
    Output->Width = Info.rcMonitor.right - Info.rcMonitor.left;
    Output->Height = Info.rcMonitor.bottom - Info.rcMonitor.top;
    Output->Primary = !!(Info.dwFlags & MONITORINFOF_PRIMARY);
    return STATUS_SUCCESS;
}

NTSTATUS
WindowCommand(HWND Window, PWINDOW_STATE State, PSURFACE_MESSAGE Message)
{
    NT_SURFACE_PLACEMENT *Placement = &Message->Data.Placement;
    ULONG Action = Placement->State;
    POINT Origin = {0};
    RECT Rect;
    DWORD Style;
    BOOL Success;

    if (Message->Operation == SurfaceGetPlacement)
    {
        if (!GetClientRect(Window, &Rect) || !ClientToScreen(Window, &Origin))
            return STATUS_UNSUCCESSFUL;
        Placement->X = Origin.x;
        Placement->Y = Origin.y;
        Placement->Width = Rect.right;
        Placement->Height = Rect.bottom;
        Placement->State = IsIconic(Window)      ? NtSurfaceMinimize
                           : State->Saved.length ? NtSurfaceFullscreen
                           : IsZoomed(Window)    ? NtSurfaceMaximize
                                                 : NtSurfaceRestore;
        return STATUS_SUCCESS;
    }
    if (Message->Operation == SurfaceMoveResize)
    {
        if (State->Saved.length || IsIconic(Window) || IsZoomed(Window))
            return STATUS_INVALID_DEVICE_STATE;
        return MoveResize(Window, Placement);
    }
    switch (Action)
    {
        case NtSurfaceFullscreen:
        {
            MONITORINFO Info = {sizeof(Info)};
            if (!GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Info))
                return STATUS_NO_SUCH_DEVICE;
            return Fullscreen(Window, State, &Info.rcMonitor);
        }
        case NtSurfaceRestore:
        case NtSurfaceMinimize:
        case NtSurfaceMaximize:
            if (State->Saved.length)
            {
                if (!LeaveFullscreen(Window, State))
                    return STATUS_UNSUCCESSFUL;
                if (Action == NtSurfaceRestore)
                    return STATUS_SUCCESS;
            }
            ShowWindow(
                Window, Action == NtSurfaceRestore    ? SW_RESTORE
                        : Action == NtSurfaceMaximize ? SW_MAXIMIZE
                                                      : SW_MINIMIZE);
            return STATUS_SUCCESS;
        case NtSurfaceActivate:
            return SetForegroundWindow(Window) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
        case NtSurfaceRaise:
        case NtSurfaceLower:
            Success = SetWindowPos(
                Window, Action == NtSurfaceRaise ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            break;
        case NtSurfaceHideFrame:
        case NtSurfaceShowFrame:
            if (State->Saved.length)
                return STATUS_INVALID_DEVICE_STATE;
            Style = GetWindowLongW(Window, GWL_STYLE);
            Style &= ~(WS_OVERLAPPEDWINDOW | WS_POPUP);
            Style |= Action == NtSurfaceShowFrame ? WS_OVERLAPPEDWINDOW : WS_POPUP;
            SetWindowLongW(Window, GWL_STYLE, Style);
            Success = SetWindowPos(
                Window, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }
    return Success ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS
SetSurfaceIcon(HWND Window, PWINDOW_STATE State, const NT_SURFACE_LAYOUT *Layout, PULONG Pixels)
{
    ULONG Width = Layout->Width, Height = Layout->Height;
    BITMAPINFO Bitmap = {{sizeof(BITMAPINFOHEADER), Width, -(LONG)Height, 1, 32}};
    ULONG Opaque = Layout->Format == NtSurfaceArgb8888 ? 0 : 0xFF000000;
    ICONINFO Info = {TRUE};
    HICON Icon = NULL;
    HDC Dc;
    PVOID Bits, Mask;
    SIZE_T Index;

    Dc = GetDC(Window);
    if (!Dc)
        return STATUS_UNSUCCESSFUL;
    Info.hbmColor = CreateDIBSection(Dc, &Bitmap, DIB_RGB_COLORS, &Bits, NULL, 0);
    ReleaseDC(Window, Dc);
    if (!Info.hbmColor)
        return STATUS_NO_MEMORY;
    for (Index = 0; Index < (SIZE_T)Width * Height; ++Index)
        ((PULONG)Bits)[Index] = Pixels[Index] | Opaque;
    Mask = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)((Width + 15) / 16) * 2 * Height);
    if (Mask)
    {
        Info.hbmMask = CreateBitmap(Width, Height, 1, 1, Mask);
        HeapFree(GetProcessHeap(), 0, Mask);
        if (Info.hbmMask)
        {
            Icon = CreateIconIndirect(&Info);
            DeleteObject(Info.hbmMask);
        }
    }
    DeleteObject(Info.hbmColor);
    if (!Icon)
        return STATUS_UNSUCCESSFUL;
    SendMessageW(Window, WM_SETICON, ICON_BIG, (LPARAM)Icon);
    SendMessageW(Window, WM_SETICON, ICON_SMALL, (LPARAM)Icon);
    if (State->Icon)
        DestroyIcon(State->Icon);
    State->Icon = Icon;
    return STATUS_SUCCESS;
}
