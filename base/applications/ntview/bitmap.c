/*
 * PROJECT:     ReactOS Native Image Viewer
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Uncompressed Windows bitmap decoding
 */

#include "bitmap.h"

NTSTATUS
BmpLayout(const BITMAPFILEHEADER *File, const BITMAPINFOHEADER *Info, LONGLONG Length, PBMP_LAYOUT Layout)
{
    ULONGLONG Stride;
    ULONG Colors = 0, Bits = Info->biBitCount;

    if (File->bfType != 0x4D42 || Info->biSize < sizeof(*Info) || Info->biPlanes != 1 || Info->biWidth <= 0 ||
        Info->biHeight == 0 || Info->biHeight == MINLONG)
        return STATUS_INVALID_IMAGE_FORMAT;
    if (Info->biCompression != BI_RGB ||
        (Bits != 1 && Bits != 4 && Bits != 8 && Bits != 16 && Bits != 24 && Bits != 32))
        return STATUS_NOT_SUPPORTED;

    if (Bits <= 8)
    {
        Colors = Info->biClrUsed ? Info->biClrUsed : (1UL << Bits);
        if (Colors > (1UL << Bits))
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    Stride = (((ULONGLONG)Info->biWidth * Bits + 31) / 32) * 4;
    Layout->BottomUp = Info->biHeight > 0;
    Layout->Height = Layout->BottomUp ? Info->biHeight : -Info->biHeight;
    if ((ULONGLONG)sizeof(*File) + Info->biSize + Colors * sizeof(ULONG) > File->bfOffBits || Stride > MAXULONG ||
        Length < File->bfOffBits || (ULONGLONG)(Length - File->bfOffBits) / Stride < Layout->Height)
        return STATUS_INVALID_IMAGE_FORMAT;
    Layout->Stride = (ULONG)Stride;
    Layout->Width = Info->biWidth;
    Layout->Bits = Bits;
    Layout->Colors = Colors;
    return STATUS_SUCCESS;
}

NTSTATUS
BmpDecodeRow(const BMP_LAYOUT *Layout, const UCHAR *Row, PULONG Pixels)
{
    ULONG X, Bits = Layout->Bits, Index, Color;

    for (X = 0; X < Layout->Width; ++X)
    {
        if (Bits <= 8)
        {
            ULONG PerByte = 8 / Bits;
            Index = (Row[X / PerByte] >> (8 - Bits - X % PerByte * Bits)) & ((1UL << Bits) - 1);
            if (Index >= Layout->Colors)
                return STATUS_INVALID_IMAGE_FORMAT;
            Color = Layout->Palette[Index] & 0xFFFFFF;
        }
        else if (Bits == 16)
        {
            /* BI_RGB uses five bits per component. Repeat the high bits to fill each byte. */
            ULONG Word = Row[0] | (Row[1] << 8);
            Color = ((Word & 0x7C00) << 9) | ((Word & 0x03E0) << 6) | ((Word & 0x001F) << 3);
            Color |= (Color >> 5) & 0x070707;
            Row += 2;
        }
        else
        {
            Color = Row[0] | (Row[1] << 8) | (Row[2] << 16);
            Row += Bits / 8;
        }
        Pixels[X] = Color;
    }
    return STATUS_SUCCESS;
}
