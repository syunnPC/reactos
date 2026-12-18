/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Clipped nearest-neighbor scaling and source-over composition
 */

#include <reactos/libs/ntcompose.h>

static BOOLEAN
ValidImage(const NT_COMPOSE_IMAGE *Image)
{
    return Image->Pixels && Image->Width && Image->Height && Image->Width <= Image->Pitch &&
           Image->Pitch <= MAXULONG_PTR / sizeof(ULONG) / Image->Height;
}

static ULONG
Over(ULONG Source, ULONG Destination)
{
    ULONG Inverse = 255 - (Source >> 24);
    ULONG Result = 0, Shift;

    if (!Inverse)
        return Source & 0xFFFFFF;
    if (Inverse == 255)
        return Destination;
    for (Shift = 0; Shift < 24; Shift += 8)
    {
        ULONG Channel = (Source >> Shift) & 255;
        Channel += (((Destination >> Shift) & 255) * Inverse + 127) / 255;
        Result |= min(Channel, 255) << Shift;
    }
    return Result;
}

static VOID
DrawLayer(const NT_COMPOSE_IMAGE *Output, const NT_SURFACE_RECT *Area, const NT_COMPOSE_LAYER *Layer)
{
    const NT_COMPOSE_IMAGE *Image = &Layer->Image;
    LONGLONG Left = max((LONGLONG)Area->X, Layer->X);
    LONGLONG Top = max((LONGLONG)Area->Y, Layer->Y);
    LONGLONG Right = min(Area->X + Area->Width, (LONGLONG)Layer->X + Layer->Width);
    LONGLONG Bottom = min(Area->Y + Area->Height, (LONGLONG)Layer->Y + Layer->Height);
    ULONGLONG Start;
    ULONG Step, Remainder, X, Y;

    if (Right <= Left || Bottom <= Top)
        return;
    /* Start at the clipped position but keep the original sampling phase. */
    Start = (ULONGLONG)(Left - Layer->X) * Image->Width;
    Step = Image->Width / Layer->Width;
    Remainder = Image->Width % Layer->Width;
    for (Y = (ULONG)Top; Y < Bottom; ++Y)
    {
        ULONG Row = (ULONG)(((ULONGLONG)Y - Layer->Y) * Image->Height / Layer->Height);
        const ULONG *Source = Image->Pixels + (SIZE_T)Row * Image->Pitch;
        PULONG Dest = Output->Pixels + (SIZE_T)Y * Output->Pitch;
        ULONG Column = (ULONG)(Start / Layer->Width);
        ULONGLONG Fraction = Start % Layer->Width;

        if (!Layer->Alpha && Layer->Width == Image->Width)
        {
            RtlCopyMemory(Dest + Left, Source + Column, (SIZE_T)(Right - Left) * sizeof(ULONG));
            continue;
        }
        for (X = (ULONG)Left; X < Right; ++X)
        {
            Dest[X] = Layer->Alpha ? Over(Source[Column], Dest[X]) : Source[Column];
            Column += Step;
            Fraction += Remainder;
            if (Fraction >= Layer->Width)
            {
                ++Column;
                Fraction -= Layer->Width;
            }
        }
    }
}

NTSTATUS NTAPI
NtCompose(
    const NT_COMPOSE_IMAGE *Output,
    const NT_SURFACE_RECT *Damage,
    ULONG Background,
    const NT_COMPOSE_LAYER *Layers,
    ULONG Count)
{
    NT_SURFACE_RECT Area;
    ULONG X, Y, Index, First = 0;
    BOOLEAN Covered = FALSE;

    if (!ValidImage(Output) || (Count && !Layers))
        return STATUS_INVALID_PARAMETER;
    Area.X = Area.Y = 0;
    Area.Width = Output->Width;
    Area.Height = Output->Height;
    if (Damage)
    {
        if (!Damage->Width || !Damage->Height || Damage->X >= Output->Width || Damage->Y >= Output->Height ||
            Damage->Width > Output->Width - Damage->X || Damage->Height > Output->Height - Damage->Y)
            return STATUS_INVALID_PARAMETER;
        Area = *Damage;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        const NT_COMPOSE_LAYER *Layer = &Layers[Index];

        if (!ValidImage(&Layer->Image) || !Layer->Width || !Layer->Height)
            return STATUS_INVALID_PARAMETER;
        if (!Layer->Alpha && Layer->X <= (LONGLONG)Area.X && Layer->Y <= (LONGLONG)Area.Y &&
            (LONGLONG)Layer->X + Layer->Width >= Area.X + Area.Width &&
            (LONGLONG)Layer->Y + Layer->Height >= Area.Y + Area.Height)
        {
            Covered = TRUE;
            First = Index;
        }
    }
    if (!Covered)
    {
        for (Y = Area.Y; Y < Area.Y + Area.Height; ++Y)
        {
            PULONG Dest = Output->Pixels + (SIZE_T)Y * Output->Pitch;
            for (X = Area.X; X < Area.X + Area.Width; ++X)
                Dest[X] = Background;
        }
    }
    for (Index = First; Index < Count; ++Index)
        DrawLayer(Output, &Area, &Layers[Index]);
    return STATUS_SUCCESS;
}
