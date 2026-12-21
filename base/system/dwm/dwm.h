/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <windows.h>
#include <dwmapi.h>
#include <stdlib.h>
#include "channel.h"

typedef struct _PREVIEW
{
    struct _PREVIEW *next;
    HWND source, dest;
    HTHUMBNAIL id;
    DWM_THUMBNAIL_PROPERTIES props;
} PREVIEW;

typedef struct _VISUAL
{
    struct _VISUAL *next;
    HWND hwnd;
    DWORD attr[DWMWA_LAST];
    MARGINS margins;
    BOOL blur, changed, taskbar, active;
    RGNDATA *region, *shape;
    DWM_COMMAND *iconic, *live;
    DWORD *blurCache;
    int cols, rows;
    RECT glass;
} VISUAL;

extern PREVIEW *previews;
extern DWORD tint, frames;
VISUAL *GetVisual(HWND hwnd);
RGNDATA *CopyMask(HRGN region);
BOOL Present(void);
void ReleaseScene(void);
