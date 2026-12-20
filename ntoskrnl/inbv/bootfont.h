/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Bounded, unhinted TrueType outlines for boot graphics
 */

#pragma once

#define BOOT_MAX_POINTS 128
#define BOOT_MAX_CONTOURS 16
#define BOOT_MAX_LAYERS 16

/* Simple glyph point flags. Y uses the corresponding X flag shifted by one. */
#define FONT_ON_CURVE 0x01
#define FONT_X_SHORT  0x02
#define FONT_REPEAT   0x08
#define FONT_X_SAME   0x10

/* Composite glyph component flags. */
#define FONT_WORD_ARGS     0x0001
#define FONT_XY_ARGS       0x0002
#define FONT_SCALE         0x0008
#define FONT_MORE          0x0020
#define FONT_XY_SCALE      0x0040
#define FONT_MATRIX        0x0080
#define FONT_INSTRUCTIONS  0x0100
#define FONT_SCALED_OFFSET 0x0800

typedef const UCHAR *FONT_BYTES;

typedef struct _BOOT_FONT
{
    FONT_BYTES Loca, Glyf;
    ULONG Length, Glyphs, Em, LongOffsets;
} BOOT_FONT;

typedef struct _BOOT_LAYER
{
    USHORT Glyph;
    UCHAR Alpha;
} BOOT_LAYER;

typedef struct _BOOT_OUTLINE
{
    LONG X[BOOT_MAX_POINTS], Y[BOOT_MAX_POINTS];
    UCHAR Flags[BOOT_MAX_POINTS];
    USHORT Ends[BOOT_MAX_CONTOURS];
    ULONG Points, Contours, Components;
} BOOT_OUTLINE;

static USHORT
FontWord(FONT_BYTES P)
{
    return (P[0] << 8) | P[1];
}

static ULONG
FontDword(FONT_BYTES P)
{
    return ((ULONG)FontWord(P) << 16) | FontWord(P + 2);
}

static FONT_BYTES
FontTable(FONT_BYTES Data, ULONG Length, ULONG Tag, ULONG Minimum, PULONG Size)
{
    ULONG Count, Offset, Bytes;
    FONT_BYTES Entry;

    if (Length < 12 || FontDword(Data) != 0x10000)
        return NULL;

    Count = FontWord(Data + 4);
    if (Count > (Length - 12) / 16)
        return NULL;

    for (Entry = Data + 12; Count; --Count, Entry += 16)
    {
        if (FontDword(Entry) != Tag)
            continue;

        Offset = FontDword(Entry + 8);
        Bytes = FontDword(Entry + 12);
        if ((Offset & 3) || Offset < 12 + 16 * FontWord(Data + 4) ||
            Offset > Length || Bytes > Length - Offset || Bytes < Minimum)
            return NULL;

        if (Size)
            *Size = Bytes;
        return Data + Offset;
    }
    return NULL;
}

/* Windows Unicode BMP subtable, format 4. idRangeOffset is relative
 * to its own word, and idDelta applies only to nonzero glyph indices. */
static ULONG
FontMap(FONT_BYTES Cmap, ULONG Length, ULONG Code)
{
    ULONG Count = FontWord(Cmap + 2);
    ULONG Offset, Bytes, SegmentBytes, Start, Delta, Range, Index;
    FONT_BYTES Record, Map;

    if (Count > (Length - 4) / 8)
        return 0;

    for (Record = Cmap + 4; Count; --Count, Record += 8)
    {
        if (FontDword(Record) != 0x00030001)
            continue;

        Offset = FontDword(Record + 4);
        if (Offset < 4 + 8 * FontWord(Cmap + 2) || Offset > Length || Length - Offset < 16)
            return 0;

        Map = Cmap + Offset;
        Bytes = FontWord(Map + 2);
        SegmentBytes = FontWord(Map + 6);
        if (FontWord(Map) != 4 || Bytes > Length - Offset ||
            !SegmentBytes || (SegmentBytes & 1) || 16 + 4 * SegmentBytes > Bytes)
        {
            return 0;
        }

        for (ULONG i = 0; i < SegmentBytes; i += 2)
        {
            if (Code > FontWord(Map + 14 + i))
                continue;

            Start = FontWord(Map + 16 + SegmentBytes + i);
            if (Code < Start)
                return 0;

            Delta = FontWord(Map + 16 + 2 * SegmentBytes + i);
            Offset = 16 + 3 * SegmentBytes + i;
            Range = FontWord(Map + Offset);
            if (!Range)
                return (Code + Delta) & 0xffff;

            Offset += Range + 2 * (Code - Start);
            if ((Range & 1) || Offset < 16 + 4 * SegmentBytes || Offset > Bytes - 2)
                return 0;

            Index = FontWord(Map + Offset);
            return Index ? (Index + Delta) & 0xffff : 0;
        }
    }
    return 0;
}

static ULONG
FontOpen(BOOT_FONT *Font, FONT_BYTES Data, ULONG Length, USHORT Code)
{
    FONT_BYTES Head = FontTable(Data, Length, 'head', 54, NULL);
    FONT_BYTES Maxp = FontTable(Data, Length, 'maxp', 32, NULL);
    ULONG Bytes;
    FONT_BYTES Cmap = FontTable(Data, Length, 'cmap', 4, &Bytes);

    if (!Head || !Maxp || !Cmap || FontDword(Head) != 0x10000 ||
        FontDword(Head + 12) != 0x5f0f3cf5 || FontWord(Head + 52) != 0 ||
        FontDword(Maxp) != 0x10000 || FontWord(Cmap) != 0)
    {
        return 0;
    }

    Font->Glyphs = FontWord(Maxp + 4);
    Font->Em = FontWord(Head + 18);
    Font->LongOffsets = FontWord(Head + 50);
    if (Font->Em < 16 || Font->Em > 16384 || Font->LongOffsets > 1)
        return 0;

    Font->Loca = FontTable(Data, Length, 'loca',
                           (Font->Glyphs + 1) << (1 + Font->LongOffsets), NULL);
    Font->Glyf = FontTable(Data, Length, 'glyf', 10, &Font->Length);
    if (!Font->Loca || !Font->Glyf)
        return 0;

    return FontMap(Cmap, Bytes, Code);
}

static ULONG
FontOffset(const BOOT_FONT *Font, ULONG Index)
{
    if (Font->LongOffsets)
        return FontDword(Font->Loca + 4 * Index);
    return 2 * FontWord(Font->Loca + 2 * Index);
}

/* COLR v0 with white layers from the first CPAL palette. Unsupported
 * colors and missing or malformed records use the base outline. */
static ULONG
FontLayers(FONT_BYTES Data, ULONG Length, ULONG Index, ULONG Glyphs, BOOT_LAYER *Layers)
{
    ULONG Size, Bases, Records, Offset, First, Count, Entries, Colors;
    FONT_BYTES Base, Record, Palette;
    FONT_BYTES Colr = FontTable(Data, Length, 'COLR', 14, &Size);

    if (!Colr || FontWord(Colr) != 0)
        return 0;

    Bases = FontWord(Colr + 2);
    Offset = FontDword(Colr + 4);
    if (Offset < 14 || Offset > Size || 6 * Bases > Size - Offset)
        return 0;

    Base = Colr + Offset;
    while (Bases && FontWord(Base) < Index)
    {
        Base += 6;
        --Bases;
    }
    if (!Bases || FontWord(Base) != Index)
        return 0;

    First = FontWord(Base + 2);
    Count = FontWord(Base + 4);
    Offset = FontDword(Colr + 8);
    Records = FontWord(Colr + 12);
    if (!Count || Count > BOOT_MAX_LAYERS || First + Count > Records ||
        Offset < 14 || Offset > Size || 4 * Records > Size - Offset)
    {
        return 0;
    }
    Record = Colr + Offset + 4 * First;

    Palette = FontTable(Data, Length, 'CPAL', 14, &Size);
    if (!Palette || FontWord(Palette) != 0 || !FontWord(Palette + 4))
        return 0;

    Entries = FontWord(Palette + 2);
    Colors = FontWord(Palette + 6);
    Offset = FontDword(Palette + 8);
    First = FontWord(Palette + 12);
    if (First + Entries > Colors || Offset < 12 + 2 * FontWord(Palette + 4) ||
        Offset > Size || 4 * Colors > Size - Offset)
    {
        return 0;
    }
    Palette += Offset + 4 * First;

    for (ULONG i = 0; i < Count; ++i, Record += 4)
    {
        ULONG Color = FontWord(Record + 2);
        FONT_BYTES Bgra;

        Layers[i].Glyph = FontWord(Record);
        if (Layers[i].Glyph >= Glyphs || Color >= Entries)
            return 0;
        Bgra = Palette + 4 * Color;
        if (Bgra[0] != 255 || Bgra[1] != 255 || Bgra[2] != 255)
            return 0;
        Layers[i].Alpha = Bgra[3];
    }
    return Count;
}

static BOOLEAN
FontSimple(BOOT_OUTLINE *Outline, FONT_BYTES P, FONT_BYTES End, ULONG Contours)
{
    ULONG First = Outline->Points, Count = 0, Repeat, Instructions;
    UCHAR Flag;

    if (!Contours || Contours > RTL_NUMBER_OF(Outline->Ends) - Outline->Contours ||
        End - P < 2 * Contours + 2)
    {
        return FALSE;
    }

    for (ULONG i = 0; i < Contours; ++i, P += 2)
    {
        ULONG Last = FontWord(P);
        if (Last < Count || Last >= RTL_NUMBER_OF(Outline->X) - First)
            return FALSE;
        Outline->Ends[Outline->Contours++] = (USHORT)(First + Last);
        Count = Last + 1;
    }

    Instructions = FontWord(P);
    P += 2;
    if (End - P < Instructions)
        return FALSE;
    P += Instructions;

    while (Outline->Points < First + Count)
    {
        if (P == End)
            return FALSE;
        Flag = *P++;
        Repeat = 1;
        if (Flag & FONT_REPEAT)
        {
            if (P == End)
                return FALSE;
            Repeat += *P++;
        }
        if (Repeat > First + Count - Outline->Points)
            return FALSE;
        while (Repeat--)
            Outline->Flags[Outline->Points++] = Flag;
    }

    for (ULONG Axis = 0; Axis < 2; ++Axis)
    {
        LONG Value = 0;
        LONG *Values = Axis ? Outline->Y : Outline->X;

        for (ULONG i = First; i < Outline->Points; ++i)
        {
            Flag = Outline->Flags[i] >> Axis;
            if (Flag & FONT_X_SHORT)
            {
                if (P == End)
                    return FALSE;
                Value += (Flag & FONT_X_SAME) ? *P : -*P;
                ++P;
            }
            else if (!(Flag & FONT_X_SAME))
            {
                if (End - P < 2)
                    return FALSE;
                Value += (SHORT)FontWord(P);
                P += 2;
            }
            if (Value < -32768 || Value > 32767)
                return FALSE;
            Values[i] = Value;
        }
    }
    return TRUE;
}

/* Products fit in 32 bits. Use unsigned operands for the low word on IA-64. */
static LONG
FontMultiply(LONG X, LONG Y)
{
    return (LONG)BootProduct((ULONG)X, (ULONG)Y);
}

static LONG
FontTransform(LONG X, LONG Y, LONG A, LONG B)
{
    return (LONG)(((LONGLONG)FontMultiply(X, A) + FontMultiply(Y, B) + 8192) >> 14);
}

static BOOLEAN
FontGlyph(const BOOT_FONT *Font, BOOT_OUTLINE *Outline, ULONG Index, ULONG Depth)
{
    ULONG Start, Limit, Base = Outline->Points;
    FONT_BYTES P, End;
    SHORT Contours;
    USHORT Flags;

    if (Index >= Font->Glyphs || Depth > 4)
        return FALSE;

    Start = FontOffset(Font, Index);
    Limit = FontOffset(Font, Index + 1);
    if (Limit > Font->Length || Start > Limit)
        return FALSE;
    if (Start == Limit)
        return Depth == 0;
    if (Limit - Start < 10)
        return FALSE;

    P = Font->Glyf + Start;
    End = Font->Glyf + Limit;
    Contours = (SHORT)FontWord(P);
    P += 10;
    if (Contours >= 0)
        return FontSimple(Outline, P, End, Contours);
    if (Contours != -1)
        return FALSE;

    /* Composite components use F2Dot14 matrices and either translation
     * arguments or a pair of coincident points in the two outlines. */
    do
    {
        ULONG First = Outline->Points, Child, Arg1, Arg2;
        LONG A = 16384, B = 0, C = 0, D = 16384, Dx, Dy;

        if (++Outline->Components > BOOT_MAX_CONTOURS || End - P < 6)
            return FALSE;
        Flags = FontWord(P);
        Child = FontWord(P + 2);
        P += 4;
        if (Flags & FONT_WORD_ARGS)
        {
            if (End - P < 4)
                return FALSE;
            Arg1 = FontWord(P);
            Arg2 = FontWord(P + 2);
            P += 4;
        }
        else
        {
            Arg1 = *P++;
            Arg2 = *P++;
        }

        switch (Flags & (FONT_SCALE | FONT_XY_SCALE | FONT_MATRIX))
        {
            case 0: break;
            case FONT_SCALE:
                if (End - P < 2)
                    return FALSE;
                A = D = (SHORT)FontWord(P);
                P += 2;
                break;
            case FONT_XY_SCALE:
                if (End - P < 4)
                    return FALSE;
                A = (SHORT)FontWord(P);
                D = (SHORT)FontWord(P + 2);
                P += 4;
                break;
            case FONT_MATRIX:
                if (End - P < 8)
                    return FALSE;
                A = (SHORT)FontWord(P);
                B = (SHORT)FontWord(P + 2);
                C = (SHORT)FontWord(P + 4);
                D = (SHORT)FontWord(P + 6);
                P += 8;
                break;
            default: return FALSE;
        }

        if (!FontGlyph(Font, Outline, Child, Depth + 1))
            return FALSE;
        for (ULONG i = First; i < Outline->Points; ++i)
        {
            LONG X = Outline->X[i], Y = Outline->Y[i];
            Outline->X[i] = FontTransform(X, Y, A, C);
            Outline->Y[i] = FontTransform(X, Y, B, D);
        }

        if (Flags & FONT_XY_ARGS)
        {
            Dx = (Flags & FONT_WORD_ARGS) ? (SHORT)Arg1 : (signed char)Arg1;
            Dy = (Flags & FONT_WORD_ARGS) ? (SHORT)Arg2 : (signed char)Arg2;
            if (Flags & FONT_SCALED_OFFSET)
            {
                LONG X = Dx, Y = Dy;
                Dx = FontTransform(X, Y, A, C);
                Dy = FontTransform(X, Y, B, D);
            }
        }
        else
        {
            if (Arg1 >= First - Base || Arg2 >= Outline->Points - First)
                return FALSE;
            Dx = Outline->X[Base + Arg1] - Outline->X[First + Arg2];
            Dy = Outline->Y[Base + Arg1] - Outline->Y[First + Arg2];
        }

        for (ULONG i = First; i < Outline->Points; ++i)
        {
            LONG X = Outline->X[i] + Dx, Y = Outline->Y[i] + Dy;
            if (X < -32768 || X > 32767 || Y < -32768 || Y > 32767)
                return FALSE;
            Outline->X[i] = X;
            Outline->Y[i] = Y;
        }
    } while (Flags & FONT_MORE);

    return !(Flags & FONT_INSTRUCTIONS) || (End - P >= 2 && FontWord(P) <= End - P - 2);
}
