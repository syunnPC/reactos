/*
 * PROJECT:     ReactOS Native Image Viewer
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     BMP file layout
 */

#pragma once

#include <ndk/umtypes.h>
#include <wingdi.h>

typedef struct _BMP_LAYOUT
{
    ULONG Width, Height, Stride, Bits;
    BOOLEAN BottomUp;
    ULONG Colors;
    ULONG Palette[256];
} BMP_LAYOUT, *PBMP_LAYOUT;

NTSTATUS
BmpLayout(const BITMAPFILEHEADER *File, const BITMAPINFOHEADER *Info, LONGLONG Length, PBMP_LAYOUT Layout);

NTSTATUS
BmpDecodeRow(const BMP_LAYOUT *Layout, const UCHAR *Row, PULONG Pixels);
