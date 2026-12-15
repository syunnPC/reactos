/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Linear framebuffer pixel conversion and cell rendering
 */

#include "blue.h"

ULONG
ScrPackColor(
    _In_ UCHAR Color,
    _In_ ULONG Mask)
{
    ULONG Pixel = 0, Bit = 0x80000000;

    /* Deposit the most significant component bits into the pixel mask. */
    while (Mask)
    {
        if (Mask & Bit)
        {
            if (Color & 0x80)
                Pixel |= Bit;
            Color = (Color << 1) | (Color >> 7);
            Mask &= ~Bit;
        }
        Bit >>= 1;
    }
    return Pixel;
}

VOID
ScrPaintCell(
    _In_ PBLUE_FRAMEBUFFER Frame,
    _In_ ULONG X,
    _In_ ULONG Y,
    _In_reads_(BLUE_FONT_HEIGHT) PUCHAR Bits,
    _In_ UCHAR Attribute)
{
    ULONG Foreground = Frame->Palette[Attribute & 0x0F];
    ULONG Background = Frame->Palette[Attribute >> 4];
    ULONG Scale = Frame->Scale, Bytes = Frame->BytesPerPixel;
    ULONG Row, Column, i, j, Pixel;
    ULONG Height = Frame->Compact ? 8 : BLUE_FONT_HEIGHT;
    PUCHAR Line = Frame->Base + (Y * Height * Frame->Stride + X * BLUE_FONT_WIDTH * Bytes) * Scale;

    for (Row = 0; Row < Height; Row++)
    {
        for (i = 0; i < Scale; i++, Line += Frame->Stride)
        {
            PUCHAR Dest = Line;
            for (Column = 0; Column < BLUE_FONT_WIDTH; Column++)
            {
                Pixel = (Bits[Frame->Compact ? Row * 2 + 1 : Row] & (0x80 >> Column)) ? Foreground : Background;
                for (j = 0; j < Scale; j++, Dest += Bytes)
                {
                    if (Bytes == 4)
                        RtlCopyMemory(Dest, &Pixel, 4);
                    else if (Bytes == 2)
                        RtlCopyMemory(Dest, &Pixel, 2);
                    else
                        RtlCopyMemory(Dest, &Pixel, 3);
                }
            }
        }
    }
}
