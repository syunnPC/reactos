/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Shared software surfaces and input events
 */

#pragma once

#include <ndk/umtypes.h>

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct _NT_SURFACE
    {
        HANDLE Port;
        ULONG Width, Height;
        /* Top-down XRGB8888, Width pixels per row. */
        PULONG Pixels;
        ULONG ManagerId, WindowId;
    } NT_SURFACE, *PNT_SURFACE;

    typedef struct _NT_SURFACE_RECT
    {
        ULONG X, Y, Width, Height;
    } NT_SURFACE_RECT;

    typedef enum _NT_SURFACE_WINDOW_ACTION
    {
        NtSurfaceRestore = 1,
        NtSurfaceMinimize,
        NtSurfaceMaximize,
        NtSurfaceFullscreen,
        NtSurfaceActivate,
        NtSurfaceRaise,
        NtSurfaceLower,
        NtSurfaceHideFrame,
        NtSurfaceShowFrame,
        NtSurfaceFit, /* Center the image and preserve its aspect ratio. */
        NtSurfaceStretch,
        NtSurfaceGuestCursor, /* The client draws the pointer inside its image. */
        NtSurfaceHostCursor,
        NtSurfaceBeginMove,
        NtSurfaceSizeLeft,
        NtSurfaceSizeRight,
        NtSurfaceSizeTop,
        NtSurfaceSizeTopLeft,
        NtSurfaceSizeTopRight,
        NtSurfaceSizeBottom,
        NtSurfaceSizeBottomLeft,
        NtSurfaceSizeBottomRight
    } NT_SURFACE_WINDOW_ACTION;

    typedef struct _NT_SURFACE_PLACEMENT
    {
        LONG X, Y; /* Client origin in desktop coordinates. */
        ULONG Width, Height;
        ULONG State;
    } NT_SURFACE_PLACEMENT;

    typedef struct _NT_SURFACE_OUTPUT
    {
        LONG X, Y;
        ULONG Width, Height;
        ULONG Primary;
    } NT_SURFACE_OUTPUT;

    typedef enum _NT_SURFACE_FORMAT
    {
        NtSurfaceXrgb8888 = 1,
        NtSurfaceRgb565,
        NtSurfaceArgb8888 /* Premultiplied alpha. */
    } NT_SURFACE_FORMAT;

    typedef struct _NT_SURFACE_LAYOUT
    {
        ULONG Width, Height;
        ULONG Stride; /* Bytes per row, top down. */
        ULONG Format;
    } NT_SURFACE_LAYOUT;

    typedef struct _NT_SURFACE_BUFFER
    {
        HANDLE Port, Section;
        NT_SURFACE_LAYOUT Layout;
        PVOID Pixels;
        BOOLEAN Busy;
    } NT_SURFACE_BUFFER, *PNT_SURFACE_BUFFER;

    typedef enum _NT_SURFACE_EVENT_TYPE
    {
        NtSurfaceCloseRequest = 1,
        NtSurfaceResize,
        NtSurfaceFocus,
        NtSurfaceKey,
        NtSurfaceText,
        NtSurfaceMotion,
        NtSurfaceButton,
        NtSurfaceScroll,
        NtSurfaceInputLost,
        NtSurfaceOutputsChanged,
        NtSurfaceBufferReleased,
        NtSurfaceClipboardChanged /* Code is the new sequence number. */
    } NT_SURFACE_EVENT_TYPE;

    typedef struct _NT_SURFACE_EVENT
    {
        ULONG Type;
        /* Surface coordinates for pointers, output dimensions for resize. */
        LONG X, Y;
        /* Keyboard scan code (bit 8: extended), UTF-16 unit or button number. */
        ULONG Code;
        LONG Value; /* Down/focused = 1, up/unfocused = 0, or signed scroll delta. */
    } NT_SURFACE_EVENT, *PNT_SURFACE_EVENT;

    /* Data is packed in format order with no terminators or padding. */
    enum
    {
        NtSurfaceClipText, NtSurfaceClipHtml, NtSurfaceClipPng, NtSurfaceClipUris,
        NtSurfaceClipCount
    };

    #define NT_SURFACE_CLIP_LIMIT (64u * 1024 * 1024)

    typedef struct _NT_SURFACE_CLIPBOARD
    {
        ULONG Generation, Formats; /* One bit per format, including empty text. */
        ULONG Length[NtSurfaceClipCount];
    } NT_SURFACE_CLIPBOARD;

    /* Subscribe without creating a window. Use WatchEvents and GetEvent as usual. */
    NTSTATUS NTAPI
    NtSurfaceOpenClipboard(PNT_SURFACE Surface);

    NTSTATUS NTAPI
    NtSurfaceQueryClipboard(PNT_SURFACE Surface, NT_SURFACE_CLIPBOARD *Info);

    /* Request one format from the queried generation. A short buffer returns
     * STATUS_BUFFER_TOO_SMALL with the required length. */
    NTSTATUS NTAPI
    NtSurfaceGetClipboard(NT_SURFACE_CLIPBOARD *Info, PVOID Data);

    /* Replace all formats at once, conditional on the queried generation. */
    NTSTATUS NTAPI
    NtSurfaceSetClipboard(NT_SURFACE_CLIPBOARD *Info, const VOID *Data);

    NTSTATUS NTAPI
    NtSurfaceOpen(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title);

    /* Create only the window. Submit independently allocated buffers to display it. */
    NTSTATUS NTAPI
    NtSurfaceCreateWindow(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title);

    NTSTATUS NTAPI
    NtSurfaceCreatePopup(PNT_SURFACE Popup, PNT_SURFACE Owner, ULONG Width, ULONG Height, PCWSTR Title);

    /* Enumerate from zero to STATUS_NO_MORE_ENTRIES. Refresh indices on NtSurfaceOutputsChanged. */
    NTSTATUS NTAPI
    NtSurfaceGetOutput(ULONG Index, NT_SURFACE_OUTPUT *Output);

    NTSTATUS NTAPI
    NtSurfaceGetWindowOutput(PNT_SURFACE Surface, PULONG Index);

    NTSTATUS NTAPI
    NtSurfaceFullscreenOnOutput(PNT_SURFACE Surface, ULONG Index);

    NTSTATUS NTAPI
    NtSurfaceGetPlacement(PNT_SURFACE Surface, NT_SURFACE_PLACEMENT *Placement);

    NTSTATUS NTAPI
    NtSurfaceMoveResize(PNT_SURFACE Surface, LONG X, LONG Y, ULONG Width, ULONG Height);

    NTSTATUS NTAPI
    NtSurfaceWindowAction(PNT_SURFACE Surface, NT_SURFACE_WINDOW_ACTION Action);

    NTSTATUS NTAPI
    NtSurfaceSetTitle(PNT_SURFACE Surface, PCWSTR Title);

    NTSTATUS NTAPI
    NtSurfaceSetIcon(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer);

    NTSTATUS NTAPI
    NtSurfaceCreateBuffer(PNT_SURFACE_BUFFER Buffer, const NT_SURFACE_LAYOUT *Layout);

    /* Register the same section again. The mapping address may change. */
    NTSTATUS NTAPI
    NtSurfaceReconnectBuffer(PNT_SURFACE_BUFFER Buffer);

    /* Zero rectangles updates the entire window. Wait for release before writing again. */
    NTSTATUS NTAPI
    NtSurfaceSubmit(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer, const NT_SURFACE_RECT *Damage, ULONG Count);

    /* NtSurfaceBufferReleased carries Tag in Code and the update status in Value.
     * Reclaim with NtSurfaceWaitBuffer, also after an NtSurfaceInputLost event. */
    NTSTATUS NTAPI
    NtSurfaceSubmitNotify(
        PNT_SURFACE Surface,
        PNT_SURFACE_BUFFER Buffer,
        const NT_SURFACE_RECT *Damage,
        ULONG Count,
        ULONG Tag);

    /* Returns the result of the queued update, independently of screen refresh. */
    NTSTATUS NTAPI
    NtSurfaceWaitBuffer(PNT_SURFACE_BUFFER Buffer);

    VOID NTAPI
    NtSurfaceDestroyBuffer(PNT_SURFACE_BUFFER Buffer);

    NTSTATUS NTAPI
    NtSurfaceSetBufferWallpaper(PNT_SURFACE_BUFFER Buffer);

    /* Recreate the window and retain its pixels. Refresh cached pixel pointers on success. */
    NTSTATUS NTAPI
    NtSurfaceReconnect(PNT_SURFACE Surface, PCWSTR Title);

    /* On return the client can write to the buffer again. NULL updates the full surface. */
    NTSTATUS NTAPI
    NtSurfacePresent(PNT_SURFACE Surface, const NT_SURFACE_RECT *Damage);

    /* Snapshot the current pixels for the session. NULL restores the desktop. */
    NTSTATUS NTAPI
    NtSurfaceSetWallpaper(PNT_SURFACE Surface);

    /* Once per window. Close the returned wait handle when finished. */
    NTSTATUS NTAPI
    NtSurfaceWatchEvents(PNT_SURFACE Surface, PHANDLE Signal);

    NTSTATUS NTAPI
    NtSurfaceGetEvent(PNT_SURFACE Surface, BOOLEAN Wait, PNT_SURFACE_EVENT Event);

    VOID NTAPI
    NtSurfaceClose(PNT_SURFACE Surface);

#ifdef __cplusplus
}
#endif
