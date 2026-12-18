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
    } NT_SURFACE, *PNT_SURFACE;

    typedef struct _NT_SURFACE_RECT
    {
        ULONG X, Y, Width, Height;
    } NT_SURFACE_RECT;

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
        NtSurfaceInputLost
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

    NTSTATUS NTAPI
    NtSurfaceOpen(PNT_SURFACE Surface, ULONG Width, ULONG Height, PCWSTR Title);

    /* Recreate the window and retain its pixels. Refresh cached pixel pointers on success. */
    NTSTATUS NTAPI
    NtSurfaceReconnect(PNT_SURFACE Surface, PCWSTR Title);

    /* On return the client can write to the buffer again. NULL updates the full surface. */
    NTSTATUS NTAPI
    NtSurfacePresent(PNT_SURFACE Surface, const NT_SURFACE_RECT *Damage);

    /* Snapshot the current pixels for the session. NULL restores the desktop. */
    NTSTATUS NTAPI
    NtSurfaceSetWallpaper(PNT_SURFACE Surface);

    NTSTATUS NTAPI
    NtSurfaceGetEvent(PNT_SURFACE Surface, BOOLEAN Wait, PNT_SURFACE_EVENT Event);

    VOID NTAPI
    NtSurfaceClose(PNT_SURFACE Surface);

#ifdef __cplusplus
}
#endif
