/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Session display port protocol
 */

#pragma once

#include <ndk/exfuncs.h>
#include <ndk/lpctypes.h>
#include <winbase.h>
#include <ndk/psfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/sefuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/libs/ntsurface.h>
#include <stdio.h>

#define SURFACE_PROTOCOL_VERSION 1

typedef enum _SURFACE_OPERATION
{
    SurfaceCreate = 1,
    SurfacePresent,
    SurfacePollEvent,
    SurfaceWaitEvent,
    SurfaceSetWallpaper,
    SurfaceClearWallpaper,
    SurfaceCreateWindow,
    SurfaceCreateBuffer,
    SurfaceQueueDamage,
    SurfaceSubmit,
    SurfaceWaitBuffer,
    SurfaceCreatePopup,
    SurfaceGetPlacement,
    SurfaceMoveResize,
    SurfaceWindowAction,
    SurfaceSetTitle,
    SurfaceSetIcon,
    SurfaceGetOutput,
    SurfaceGetWindowOutput,
    SurfaceFullscreenOnOutput,
    SurfaceSubmitNotify,
    SurfaceWatchEvents,
    SurfaceOpenClipboard,
    SurfaceQueryClipboard,
    SurfaceGetClipboard,
    SurfaceSetClipboard
} SURFACE_OPERATION;

typedef struct _SURFACE_MESSAGE
{
    PORT_MESSAGE Header;
    ULONG Version;
    ULONG Operation;
    NTSTATUS Status;
    union
    {
        struct
        {
            ULONG Width, Height;
            ULONG TitleBytes; /* The initial view contains the UTF-16 title. */
            ULONG ManagerId, OwnerId;
        } Create;
        struct
        {
            ULONG ManagerId, WindowId;
            ULONG Count, Tag;
        } Submit;
        struct
        {
            ULONG Index;
            NT_SURFACE_RECT Rect;
        } Region;
        NT_SURFACE_LAYOUT Layout;
        NT_SURFACE_PLACEMENT Placement;
        ULONG OutputIndex;
        NT_SURFACE_OUTPUT Output;
        NT_SURFACE_RECT Damage;
        NT_SURFACE_EVENT Event;
        LUID Watch;
        NT_SURFACE_CLIPBOARD Clipboard;
    } Data;
} SURFACE_MESSAGE, *PSURFACE_MESSAGE;

static __inline BOOLEAN
SurfaceClipboardSize(const NT_SURFACE_CLIPBOARD *Info, BOOLEAN Set, PULONG Size)
{
    ULONG i, Bytes = 0;
    if (Info->Formats >= (1u << NtSurfaceClipCount) ||
        (!Set && (!Info->Formats || (Info->Formats & (Info->Formats - 1)))))
        return FALSE;
    for (i = 0; i < NtSurfaceClipCount; ++i)
    {
        if ((Info->Length[i] && !(Info->Formats & (1u << i))) ||
            Info->Length[i] > NT_SURFACE_CLIP_LIMIT - Bytes)
            return FALSE;
        Bytes += Info->Length[i];
    }
    *Size = Bytes;
    return TRUE;
}

static __inline VOID
SurfacePortName(PUNICODE_STRING Name, PWSTR Buffer)
{
    ULONG Session = NtCurrentPeb()->SessionId;

    TOKEN_STATISTICS Statistics;
    HANDLE Token;
    ULONG Size;

    /* The smallest caller buffer has 64 WCHARs, including the terminator. */
    if (NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token)))
    {
        NTSTATUS Status = NtQueryInformationToken(Token, TokenStatistics, &Statistics, sizeof(Statistics), &Size);
        NtClose(Token);
        if (NT_SUCCESS(Status) &&
            (Statistics.AuthenticationId.HighPart || Statistics.AuthenticationId.LowPart != 0x3e7))
        {
            if (Session)
                _swprintf(Buffer, L"\\Sessions\\%lu\\BaseNamedObjects\\Surf.%08lx%08lx", Session,
                          Statistics.AuthenticationId.HighPart, Statistics.AuthenticationId.LowPart);
            else
                _swprintf(Buffer, L"\\BaseNamedObjects\\Surf.%08lx%08lx",
                          Statistics.AuthenticationId.HighPart, Statistics.AuthenticationId.LowPart);
            RtlInitUnicodeString(Name, Buffer);
            return;
        }
    }
    if (Session)
        _swprintf(Buffer, L"\\Sessions\\%lu\\BaseNamedObjects\\ReactOS.Surface", Session);
    else
        wcscpy(Buffer, L"\\BaseNamedObjects\\ReactOS.Surface");
    RtlInitUnicodeString(Name, Buffer);
}

static __inline VOID
SurfaceWatchName(PUNICODE_STRING Name, PWSTR Buffer, LUID Id)
{
    _swprintf(Buffer, L"\\RPC Control\\NtSurface-%08lx%08lx", Id.HighPart, Id.LowPart);
    RtlInitUnicodeString(Name, Buffer);
}

static __inline NTSTATUS
SurfaceWatch(PHANDLE Signal, ULONG Count, PLUID Id)
{
    WCHAR Buffer[64];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    if (*Signal)
        return STATUS_DEVICE_BUSY;
    Status = NtAllocateLocallyUniqueId(Id);
    if (!NT_SUCCESS(Status))
        return Status;
    SurfaceWatchName(&Name, Buffer, *Id);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    return NtCreateEvent(Signal, EVENT_MODIFY_STATE, &Attributes, NotificationEvent, Count != 0);
}

static __inline BOOLEAN
SurfaceValidSize(ULONG Width, ULONG Height)
{
    return Width && Height && Width <= MAXLONG && Height <= MAXLONG &&
           Width <= (MAXULONG_PTR >> 1) / sizeof(ULONG) / Height;
}

static __inline BOOLEAN
SurfaceValidLayout(const NT_SURFACE_LAYOUT *Layout)
{
    ULONG Bytes;

    switch (Layout->Format)
    {
        case NtSurfaceXrgb8888:
        case NtSurfaceArgb8888:
            Bytes = 4;
            break;
        case NtSurfaceRgb565:
            Bytes = 2;
            break;
        default:
            return FALSE;
    }
    return SurfaceValidSize(Layout->Width, Layout->Height) && Layout->Width <= Layout->Stride / Bytes &&
           Layout->Stride <= (MAXULONG_PTR >> 1) / Layout->Height;
}

static __inline BOOLEAN
SurfaceValidDamage(ULONG Width, ULONG Height, const NT_SURFACE_RECT *Rect)
{
    return Rect->Width && Rect->Height && Rect->X < Width && Rect->Y < Height && Rect->Width <= Width - Rect->X &&
           Rect->Height <= Height - Rect->Y;
}
