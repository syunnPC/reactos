/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Software composition of top-down pixel buffers
 */

#pragma once

#include <reactos/libs/ntsurface.h>

typedef struct _NT_COMPOSE_IMAGE
{
    PULONG Pixels;
    ULONG Width, Height, Pitch; /* Pitch in pixels. */
} NT_COMPOSE_IMAGE;

typedef struct _NT_COMPOSE_LAYER
{
    NT_COMPOSE_IMAGE Image;
    LONG X, Y;
    ULONG Width, Height;
    BOOLEAN Alpha; /* Premultiplied ARGB8888 if set, XRGB8888 otherwise. */
} NT_COMPOSE_LAYER;

#ifdef __cplusplus
extern "C"
{
#endif

    /* Layers are ordered from back to front. Output is XRGB8888 and must not alias a source. */
    NTSTATUS NTAPI
    NtCompose(
        const NT_COMPOSE_IMAGE *Output,
        const NT_SURFACE_RECT *Damage,
        ULONG Background,
        const NT_COMPOSE_LAYER *Layers,
        ULONG Count);

#ifdef __cplusplus
}
#endif
