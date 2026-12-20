/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Physical display output
 */

#pragma once

#include <reactos/libs/ntcompose.h>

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

NTSTATUS NTAPI
NtDisplayPresent(PNT_DISPLAY Display, const NT_SURFACE_RECT *Damage);

VOID NTAPI
NtDisplayClose(PNT_DISPLAY Display);

#ifdef __cplusplus
}
#endif
