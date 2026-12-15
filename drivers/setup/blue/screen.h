/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Console cell storage and bitmap rendering
 */

#pragma once

#define BLUE_FONT_WIDTH  8
#define BLUE_FONT_HEIGHT 16

typedef struct _BLUE_GLYPH
{
    ULONG Code : 31;
    ULONG Wide : 1;
    UCHAR Bits[32];
} BLUE_GLYPH;

typedef struct _BLUE_CELL
{
    const BLUE_GLYPH *Glyph;
    UCHAR Character;
    UCHAR Attribute;
    BOOLEAN Wide;
    BOOLEAN Trail;
    BOOLEAN Dirty;
} BLUE_CELL, *PBLUE_CELL;

typedef struct _BLUE_SCREEN
{
    PBLUE_CELL Cells;
    USHORT Columns, Rows;
    USHORT CursorX, CursorY;
    ULONG CursorSize;
    INT CursorVisible;
    USHORT CharAttribute;
    ULONG Mode;
    PUCHAR FontBitfield;
    BOOLEAN Unicode;
} BLUE_SCREEN, *PBLUE_SCREEN;

typedef struct _BLUE_FRAMEBUFFER
{
    PUCHAR Base;
    ULONG Stride;
    ULONG BytesPerPixel;
    ULONG Scale;
    BOOLEAN Compact;
    ULONG Palette[16];
} BLUE_FRAMEBUFFER, *PBLUE_FRAMEBUFFER;

VOID
ScrSetByte(
    PBLUE_SCREEN Screen,
    ULONG Offset,
    UCHAR Character);

ULONG
ScrWriteText(
    PBLUE_SCREEN Screen,
    PVOID Buffer,
    ULONG Length,
    BOOLEAN Unicode);

VOID
ScrGetBitmap(
    PBLUE_SCREEN Screen,
    ULONG Offset,
    PUCHAR Bits);

ULONG
ScrPackColor(
    UCHAR Color,
    ULONG Mask);

VOID
ScrPaintCell(
    PBLUE_FRAMEBUFFER Frame,
    ULONG X,
    ULONG Y,
    PUCHAR Bits,
    UCHAR Attribute);
