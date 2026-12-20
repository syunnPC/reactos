/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Physical display output
 */

#pragma once

#include <reactos/libs/ntcompose.h>
#include <reactos/drivers/blue/display.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _NT_DISPLAY
{
    HANDLE Handle;
    NT_COMPOSE_IMAGE Image;
} NT_DISPLAY, *PNT_DISPLAY;

NTSTATUS NTAPI
NtDisplayOpen(PNT_DISPLAY Display);

/* A console owner can duplicate its existing screen handle. Query-only
 * opens leave the console in text mode and allocate no pixel buffer. */
NTSTATUS NTAPI
NtDisplayOpenEx(_Out_ PNT_DISPLAY Display, _In_opt_ HANDLE Screen, _In_ BOOLEAN QueryOnly);

NTSTATUS NTAPI
NtDisplayPresent(PNT_DISPLAY Display, const NT_SURFACE_RECT *Damage);

NTSTATUS NTAPI
NtDisplayEnumMode(_In_ PNT_DISPLAY Display, _In_ ULONG Index, _Out_ BOOT_DISPLAY_MODE *Mode);

/* A geometry change replaces Image.Pixels. Query after a timed rollback
 * before taking pointers into the new image. */
NTSTATUS NTAPI
NtDisplayQueryMode(_Inout_ PNT_DISPLAY Display, _Out_ BOOT_DISPLAY_STATE *State);

NTSTATUS NTAPI
NtDisplaySetMode(_Inout_ PNT_DISPLAY Display, _In_ ULONG Index, _In_ ULONG ConfirmTimeoutMs);

NTSTATUS NTAPI
NtDisplayConfirmMode(_In_ PNT_DISPLAY Display);

NTSTATUS NTAPI
NtDisplayResetMode(_Inout_ PNT_DISPLAY Display);

VOID NTAPI
NtDisplayClose(PNT_DISPLAY Display);

#ifdef __cplusplus
}
#endif
