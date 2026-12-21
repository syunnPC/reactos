/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* Private NtUserGetDCEx operations. The screen DC remains the presentation DC. */
#define DCX_DWM_QUERY    0x44574d01
#define DCX_DWM_ATTACH   0x44574d02
#define DCX_DWM_DETACH   0x44574d03
#define DCX_DWM_SNAPSHOT 0x44574d04
#define DCX_DWM_READY    0x44574d05

typedef struct _DWM_SURFACE_INFO
{
    HWND Window;
    RECT Bounds, Client, Dirty;
    const DWORD *Bits;
    DWORD Style, ExStyle, LayerFlags;
    COLORREF Key;
    BYTE Alpha, PerPixel;
} DWM_SURFACE_INFO;

typedef struct _DWM_SCENE
{
    ULONG Capacity;
    DWM_SURFACE_INFO Windows[1]; /* top to bottom */
} DWM_SCENE;

#ifdef _WIN32K_
BOOL FASTCALL DwmRedirected(PWND Window);
VOID FASTCALL DwmBeginDraw(PDC Dc, const RECT *Rect);
VOID FASTCALL DwmEndDraw(PDC Dc);
VOID FASTCALL DwmReadLayer(PWND Window, DWM_SURFACE_INFO *Info);
VOID FASTCALL DwmLayerChanged(PWND Window, DWORD Flags, BYTE Alpha, COLORREF Key, BOOL PerPixel);
#else
#define DWM_DEFAULT_COLOR 0x6b74b8fc
#define DWM_CLASS L"ReactOS.Dwm"
#define DWM_REGION_LIMIT (256 * 1024)
#define DWM_BITMAP_LIMIT (8 * 1024 * 1024)
#define DWM_PACKET 0x44574d31
enum DWM_REQUEST
{
    DwmToggle, DwmMargins, DwmBlur, DwmSet, DwmGet, DwmRegister, DwmUpdate,
    DwmUnregister, DwmSource, DwmSync, DwmColor, DwmFrames, DwmInvalidate,
    DwmIconicBitmap, DwmLiveBitmap
};

typedef struct _DWM_COMMAND
{
    UINT Request;
    HWND Window, Source;
    HTHUMBNAIL Thumbnail;
    DWORD Attribute, Value;
    MARGINS Margins;
    DWM_THUMBNAIL_PROPERTIES Props;
    SIZE BitmapSize;
    POINT Position;
    DWORD DataSize;
    /* Optional serialized RGNDATA or top-down 32-bit DIB follows */
} DWM_COMMAND;

static inline HWND DwmServer(void)
{
    return (HWND)GetDCEx(NULL, NULL, DCX_DWM_QUERY);
}
#endif
