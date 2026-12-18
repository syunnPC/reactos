/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native desktop presentation
 */

#pragma once

#include <reactos/libs/ntcompose.h>

typedef struct _FRAME
{
    NT_COMPOSE_IMAGE Image;
    BOOLEAN Fit, Alpha;
} FRAME, *PFRAME;

PFRAME
FindFrame(HWND Window);

VOID
GetFrameRect(HWND Window, PFRAME Frame, PRECT Rect);

VOID
PaintFrame(HWND Window, PFRAME Frame, ULONG Background);
