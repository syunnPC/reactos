/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native desktop state, owned by the port receiver
 */

#pragma once

#include <ndk/lpcfuncs.h>
#include <ndk/obfuncs.h>
#include <reactos/subsys/surface.h>
#include <reactos/libs/ntdisplay.h>

#define BORDER 4
#define CAPTION 26
#define BUTTON 24
#define CURSOR_WIDTH 12
#define CURSOR_HEIGHT 18

typedef struct _CLIENT
{
    HANDLE Port, Signal;
    REMOTE_PORT_VIEW View;
    HANDLE ProcessId;
    NT_SURFACE_LAYOUT Layout;
    NT_SURFACE_RECT *Damage;
    ULONG DamageCount, Capacity;
    NTSTATUS Result;

    ULONG WindowId;
    LIST_ENTRY Link;
    struct _CLIENT *Owner;
    RECT Rect, Normal;
    ULONG State, BeforeFullscreen;
    BOOLEAN Framed, Fit, Minimized, GuestCursor;
    NT_COMPOSE_LAYER Frame, Icon;
    NT_COMPOSE_IMAGE Title;

    SURFACE_MESSAGE Waiter;
    ULONG Head, Count;
    NT_SURFACE_EVENT Events[128];
} CLIENT, *PCLIENT;

#define WindowFromLink(Entry) CONTAINING_RECORD(Entry, CLIENT, Link)

extern LIST_ENTRY Windows;
extern PCLIENT Focus;
extern NT_DISPLAY Display;
extern NT_COMPOSE_LAYER Wallpaper;
extern RECT Screen;
extern POINT Cursor;

static __inline VOID
FreeMemory(PVOID Pointer)
{
    if (Pointer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Pointer);
}

static __inline BOOLEAN
HasFrame(PCLIENT Window)
{
    return Window->Framed && Window->State != NtSurfaceFullscreen;
}

VOID QueueEvent(PCLIENT Client, ULONG Type, LONG X, LONG Y, ULONG Code, LONG Value);
VOID CreateWindowState(PCLIENT Window, ULONG Width, ULONG Height);
VOID DestroyWindowState(PCLIENT Window);
BOOLEAN Visible(PCLIENT Window);
RECT WindowBounds(PCLIENT Window);
RECT ImageRect(PCLIENT Window);
VOID Activate(PCLIENT Window);
VOID CycleWindows(VOID);
NTSTATUS MoveResize(PCLIENT Window, LONG X, LONG Y, ULONG Width, ULONG Height);
NTSTATUS WindowAction(PCLIENT Window, ULONG Action);
NTSTATUS WindowCommand(PCLIENT Window, PSURFACE_MESSAGE Message);

VOID InitializeDesktop(VOID);
VOID Invalidate(RECT Rect);
VOID InvalidateCaption(PCLIENT Window);
NTSTATUS PaintDesktop(VOID);
NTSTATUS SetTitle(PCLIENT Window, PWSTR Text, ULONG Bytes);

NTSTATUS StartInput(VOID);
BOOLEAN HandleInput(PPORT_MESSAGE Message);
VOID ReleaseCapture(PCLIENT Window);
