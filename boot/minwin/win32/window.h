/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native surface window state
 */

#pragma once

typedef struct _WINDOW_STATE
{
    WINDOWPLACEMENT Saved;
    DWORD Style;
    HICON Icon;
} WINDOW_STATE, *PWINDOW_STATE;

NTSTATUS
OutputCommand(HWND Window, PWINDOW_STATE State, PSURFACE_MESSAGE Message);

VOID
UpdateFullscreen(HWND Window);

NTSTATUS
WindowCommand(HWND Window, PWINDOW_STATE State, PSURFACE_MESSAGE Message);

NTSTATUS
SetSurfaceIcon(HWND Window, PWINDOW_STATE State, const NT_SURFACE_LAYOUT *Layout, PULONG Pixels);
