/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Text output and glyph lookup
 */

#include "blue.h"
#include "glyphs.h"

static const BLUE_GLYPH *
ScrLookupGlyph(
    _In_ ULONG Code)
{
    ULONG Low = 0, High = RTL_NUMBER_OF(BlueGlyphs);

    while (Low < High)
    {
        ULONG Mid = Low + (High - Low) / 2;
        if (BlueGlyphs[Mid].Code < Code)
            Low = Mid + 1;
        else if (BlueGlyphs[Mid].Code > Code)
            High = Mid;
        else
            return &BlueGlyphs[Mid];
    }
    return NULL;
}

static VOID
ScrStoreByte(
    _Inout_ PBLUE_CELL Cell,
    _In_ UCHAR Character)
{
    Cell->Character = Character;
    Cell->Glyph = NULL;
    Cell->Wide = Cell->Trail = FALSE;
    Cell->Dirty = TRUE;
}

/* A byte write to either half of a wide glyph also erases its other half. */
VOID
ScrSetByte(
    _Inout_ PBLUE_SCREEN Screen,
    _In_ ULONG Offset,
    _In_ UCHAR Character)
{
    PBLUE_CELL Cell = &Screen->Cells[Offset];

    if (Cell->Wide)
        ScrStoreByte(Cell + 1, ' ');
    else if (Cell->Trail)
        ScrStoreByte(Cell - 1, ' ');
    ScrStoreByte(Cell, Character);
}

static VOID
ScrNewLine(
    _Inout_ PBLUE_SCREEN Screen)
{
    ULONG i, LastRow;
    PBLUE_CELL Cells = Screen->Cells;

    Screen->CursorX = 0;
    if (++Screen->CursorY < Screen->Rows)
        return;

    Screen->CursorY--;
    LastRow = Screen->CursorY * Screen->Columns;
    RtlMoveMemory(Cells, Cells + Screen->Columns, LastRow * sizeof(*Cells));
    for (i = 0; i < LastRow; i++)
        Cells[i].Dirty = TRUE;
    for (; i < LastRow + Screen->Columns; i++)
    {
        ScrStoreByte(&Cells[i], ' ');
        Cells[i].Attribute = Screen->CharAttribute;
    }
}

static VOID
ScrAdvance(
    _Inout_ PBLUE_SCREEN Screen,
    _In_ ULONG Width)
{
    Screen->CursorX += Width;
    if (Screen->CursorX < Screen->Columns)
        return;

    if (Screen->Mode & ENABLE_WRAP_AT_EOL_OUTPUT)
        ScrNewLine(Screen);
    else
        Screen->CursorX = Screen->Columns - 1;
}

static BOOLEAN
ScrProcessControl(
    _Inout_ PBLUE_SCREEN Screen,
    _In_ ULONG Code,
    _In_ BOOLEAN Unicode)
{
    ULONG Offset = Screen->CursorY * Screen->Columns + Screen->CursorX;
    ULONG Count;

    switch (Code)
    {
        case '\b':
            if (Offset)
                Offset--;
            if (Screen->Cells[Offset].Trail)
                Offset--;
            Screen->CursorX = Offset % Screen->Columns;
            Screen->CursorY = Offset / Screen->Columns;
            /* Unicode editors use BS to move over a glyph without erasing it. */
            if (Unicode)
                break;
            if (Screen->Cells[Offset].Wide)
                Screen->Cells[Offset + 1].Attribute = Screen->CharAttribute;
            ScrSetByte(Screen, Offset, ' ');
            Screen->Cells[Offset].Attribute = Screen->CharAttribute;
            break;

        case '\n':
            ScrNewLine(Screen);
            break;

        case '\r':
            Screen->CursorX = 0;
            break;

        case '\t':
            Count = min(TAB_WIDTH - Screen->CursorX % TAB_WIDTH, Screen->Columns - Screen->CursorX);
            while (Count--)
            {
                ScrSetByte(Screen, Offset, ' ');
                Screen->Cells[Offset++].Attribute = Screen->CharAttribute;
                ScrAdvance(Screen, 1);
            }
            break;

        default:
            return FALSE;
    }
    return TRUE;
}

/* Combine kana followed by a combining voiced or semi-voiced sound mark. */
static BOOLEAN
ScrComposeKana(
    _Inout_ PBLUE_SCREEN Screen,
    _In_ ULONG Mark)
{
    ULONG Offset = Screen->CursorY * Screen->Columns + Screen->CursorX;
    ULONG Code, Kana;
    PBLUE_CELL Cell;

    if (Offset < 2 || !Screen->Cells[Offset - 1].Trail)
        return FALSE;
    Cell = &Screen->Cells[Offset - 2];
    Code = Cell->Glyph->Code;
    if (Code < 0x3041 || Code > 0x30FD)
        return FALSE;

    Kana = Code >= 0x30A1 ? Code - 0x60 : Code;
    if (Kana >= 0x306F && Kana <= 0x307B && (Kana - 0x306F) % 3 == 0)
        Code += Mark == 0x3099 ? 1 : 2;
    else if (Mark == 0x309A)
        return FALSE;
    else if (Kana == 0x3046)
        Code += 0x4E;
    else if (Code >= 0x30EF && Code <= 0x30F2)
        Code += 8;
    else if (
        (Kana >= 0x304B && Kana <= 0x3061 && (Kana & 1)) || Kana == 0x3064 || Kana == 0x3066 || Kana == 0x3068 ||
        Kana == 0x309D)
        Code++;
    else
        return FALSE;

    Cell[0].Glyph = Cell[1].Glyph = ScrLookupGlyph(Code);
    Cell[0].Dirty = Cell[1].Dirty = TRUE;
    return TRUE;
}

static VOID
ScrPutCharacter(
    _Inout_ PBLUE_SCREEN Screen,
    _In_ ULONG Code,
    _In_ BOOLEAN Unicode)
{
    ULONG Offset, Width = 1;
    const BLUE_GLYPH *Glyph = NULL;
    UCHAR Bytes[2] = {'?', ' '};
    PBLUE_CELL Cell;

    if ((Screen->Mode & ENABLE_PROCESSED_OUTPUT) && ScrProcessControl(Screen, Code, Unicode))
        return;

    if (Unicode)
    {
        if ((Code == 0x3099 || Code == 0x309A) && ScrComposeKana(Screen, Code))
            return;
        if ((Code >= 0xFE00 && Code <= 0xFE0F) || (Code >= 0xE0100 && Code <= 0xE01EF))
            return;

        Glyph = ScrLookupGlyph(Code);
        if (Glyph && Glyph->Wide && Screen->CursorX + 1 == Screen->Columns)
        {
            if (Screen->Columns > 1 && (Screen->Mode & ENABLE_WRAP_AT_EOL_OUTPUT))
                ScrNewLine(Screen);
            else
                Glyph = NULL;
        }
        if (!Glyph)
            Glyph = ScrLookupGlyph(0xFFFD);
        Width = Glyph->Wide ? 2 : 1;
        if (Code < 0x80)
            Bytes[0] = (UCHAR)Code;
        else if (Code <= 0xFFFF)
        {
            WCHAR Ch = (WCHAR)Code;
            RtlUnicodeToOemN((PCHAR)Bytes, Width, NULL, &Ch, sizeof(Ch));
        }
    }
    else
    {
        Bytes[0] = (UCHAR)Code;
    }

    Offset = Screen->CursorY * Screen->Columns + Screen->CursorX;
    Cell = &Screen->Cells[Offset];
    ScrSetByte(Screen, Offset, Bytes[0]);
    if (Width == 2)
    {
        ScrSetByte(Screen, Offset + 1, Bytes[1]);
        Cell[0].Wide = Cell[1].Trail = TRUE;
        Cell[1].Glyph = Glyph;
        Cell[1].Attribute = Screen->CharAttribute;
    }
    Cell->Glyph = Glyph;
    Cell->Attribute = Screen->CharAttribute;
    ScrAdvance(Screen, Width);
}

ULONG
ScrWriteText(
    _Inout_ PBLUE_SCREEN Screen,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _In_ BOOLEAN Unicode)
{
    PUCHAR Bytes = Buffer;
    PWCHAR Text = Buffer;
    ULONG i, Offset, Code;

    if (!Unicode && !(Screen->Mode & ENABLE_PROCESSED_OUTPUT))
    {
        /* Raw writes contain interleaved character and attribute bytes. */
        Offset = Screen->CursorY * Screen->Columns + Screen->CursorX;
        Length = min(Length, (Screen->Rows * Screen->Columns - Offset) * 2);
        for (i = 0; i < Length; i += 2)
        {
            ScrSetByte(Screen, Offset, Bytes[i]);
            if (i + 1 < Length)
                Screen->Cells[Offset++].Attribute = Bytes[i + 1];
        }
        Screen->CursorX = Offset % Screen->Columns;
        Screen->CursorY = min(Offset / Screen->Columns, (ULONG)Screen->Rows - 1);
        return Length;
    }

    if (Unicode)
    {
        Screen->Unicode = TRUE;
        for (i = 0; i < Length / sizeof(WCHAR); i++)
        {
            Code = Text[i];
            if (Code >= 0xD800 && Code <= 0xDBFF && i + 1 < Length / sizeof(WCHAR) && Text[i + 1] >= 0xDC00 &&
                Text[i + 1] <= 0xDFFF)
            {
                Code = 0x10000 + ((Code - 0xD800) << 10) + (Text[++i] - 0xDC00);
            }
            ScrPutCharacter(Screen, Code, TRUE);
        }
    }
    else
    {
        for (i = 0; i < Length; i++)
            ScrPutCharacter(Screen, Bytes[i], FALSE);
    }
    return Length;
}

VOID
ScrGetBitmap(
    _In_ PBLUE_SCREEN Screen,
    _In_ ULONG Offset,
    _Out_writes_(BLUE_FONT_HEIGHT) PUCHAR Bits)
{
    PBLUE_CELL Cell = &Screen->Cells[Offset];
    const UCHAR *Font;
    ULONG i;

    if (Cell->Glyph)
    {
        ULONG Width = Cell->Glyph->Wide ? 2 : 1;
        for (i = 0; i < BLUE_FONT_HEIGHT; i++)
            Bits[i] = Cell->Glyph->Bits[i * Width + Cell->Trail];
    }
    else
    {
        Font = Screen->FontBitfield ? Screen->FontBitfield : BlueOemFont;
        for (i = 0; i < BLUE_FONT_HEIGHT; i++)
            Bits[i] = Font[Cell->Character * 8 + i / 2];
    }

    if (Screen->CursorVisible && Offset == Screen->CursorY * Screen->Columns + Screen->CursorX)
    {
        ULONG Height = Screen->CursorSize * BLUE_FONT_HEIGHT / 100;
        for (i = BLUE_FONT_HEIGHT - max(Height, 1); i < BLUE_FONT_HEIGHT; i++)
            Bits[i] ^= 0xFF;
    }
}

const UCHAR *
ScrDefaultFont(VOID)
{
    return BlueOemFont;
}
