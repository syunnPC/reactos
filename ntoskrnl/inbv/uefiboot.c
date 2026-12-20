/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Native UEFI boot animation
 */

#include <ntoskrnl.h>
#include "inbv/logo.h"
#include <drivers/bootvid/bootgraphics.h>

#include "bootfont.h"
#include <bootspin.h>

#define BOOT_EMBLEM 0xe000
#define BOOT_FIRST_FRAME 0xe052
#define BOOT_FRAME_COUNT 120
#define BOOT_FRAME_TIME 250000 /* 25 ms in 100 ns units */
#define BOOT_MAX_SIZE 1024

typedef struct _BOOT_EDGE
{
    SHORT X0, Y0, X1, Y1;
} BOOT_EDGE;

typedef struct _BOOT_RASTER
{
    BOOT_OUTLINE Outline;
    BOOT_EDGE Edges[16 * BOOT_MAX_POINTS];
    ULONG EdgeCount, LayerEnds[2];
    SHORT Crossings[4 * BOOT_MAX_SIZE + 1][4];
    UCHAR Coverage[BOOT_MAX_SIZE][4];
} BOOT_RASTER;

/* Coordinates use sixteenths of a pixel. Horizontal edges never cross
 * a scanline. The other edges retain their direction for winding. */
static VOID
BootLine(BOOT_RASTER *Raster, LONG X0, LONG Y0, LONG X1, LONG Y1)
{
    BOOT_EDGE *Edge;

    if (Y0 == Y1)
        return;

    Edge = &Raster->Edges[Raster->EdgeCount++];
    Edge->X0 = (SHORT)X0;
    Edge->Y0 = (SHORT)Y0;
    Edge->X1 = (SHORT)X1;
    Edge->Y1 = (SHORT)Y1;
}

static VOID
BootCurve(BOOT_RASTER *Raster, LONG X0, LONG Y0, LONG Cx, LONG Cy, LONG X1, LONG Y1)
{
    LONG X = X0, Y = Y0, Step = 16;
    LONG Ax = X1 - 2 * Cx + X0, Ay = Y1 - 2 * Cy + Y0;
    LONG Error = max(abs(Ax), abs(Ay));

    /* Subdivision quarters the maximum deviation from the chord.
     * At most 16 edges per point, including the closing segment. */
    while (Step > 1 && Error > 4)
    {
        Step >>= 1;
        Error >>= 2;
    }
    for (LONG t = Step; t < 16; t += Step)
    {
        LONG Square = FontMultiply(t, t);
        LONG NextX = X0 + ((FontMultiply(Cx - X0, 32 * t) + FontMultiply(Ax, Square) + 128) >> 8);
        LONG NextY = Y0 + ((FontMultiply(Cy - Y0, 32 * t) + FontMultiply(Ay, Square) + 128) >> 8);
        BootLine(Raster, X, Y, NextX, NextY);
        X = NextX;
        Y = NextY;
    }
    BootLine(Raster, X, Y, X1, Y1);
}

static VOID
BootContour(BOOT_RASTER *Raster, ULONG First, ULONG Last)
{
    BOOT_OUTLINE *Shape = &Raster->Outline;
    LONG StartX, StartY, X, Y, Cx = 0, Cy = 0;
    BOOLEAN Pending = FALSE;

    if (Shape->Flags[First] & FONT_ON_CURVE)
    {
        StartX = Shape->X[First];
        StartY = Shape->Y[First];
        ++First;
    }
    else if (Shape->Flags[Last] & FONT_ON_CURVE)
    {
        StartX = Shape->X[Last];
        StartY = Shape->Y[Last];
        --Last;
    }
    else
    {
        StartX = (Shape->X[First] + Shape->X[Last]) / 2;
        StartY = (Shape->Y[First] + Shape->Y[Last]) / 2;
    }

    X = StartX;
    Y = StartY;
    for (ULONG i = First; i <= Last + 1; ++i)
    {
        LONG Nx = i > Last ? StartX : Shape->X[i];
        LONG Ny = i > Last ? StartY : Shape->Y[i];
        if (i <= Last && !(Shape->Flags[i] & FONT_ON_CURVE))
        {
            if (Pending)
            {
                LONG Mx = (Cx + Nx) / 2, My = (Cy + Ny) / 2;
                BootCurve(Raster, X, Y, Cx, Cy, Mx, My);
                X = Mx;
                Y = My;
            }
            Cx = Nx;
            Cy = Ny;
            Pending = TRUE;
        }
        else
        {
            if (Pending)
                BootCurve(Raster, X, Y, Cx, Cy, Nx, Ny);
            else
                BootLine(Raster, X, Y, Nx, Ny);
            X = Nx;
            Y = Ny;
            Pending = FALSE;
        }
    }
}

static VOID
BootScanLine(BOOT_RASTER *Raster, LONG Y, ULONG Size, ULONG Layers)
{
    LONG Left = 4 * Size, Right = 0;
    LONG W0 = 0, W1 = 0, W2 = 0;
    ULONG Layer = 0;

    for (ULONG i = 0; i < Raster->EdgeCount; ++i)
    {
        const BOOT_EDGE *Edge = &Raster->Edges[i];
        LONG X, Dx, Dy, Numerator;

        if ((Edge->Y0 > Y) == (Edge->Y1 > Y))
            continue;
        while (Layer + 1 < Layers && i >= Raster->LayerEnds[Layer])
            ++Layer;

        Dx = Edge->X1 - Edge->X0;
        Dy = Edge->Y1 - Edge->Y0;
        /* Intersect at Y, rounding up to the first sample at or to the
         * right of the crossing. Sample centres are at 4n + 2. */
        Numerator = FontMultiply(Edge->X0 - 2, Dy) + FontMultiply(Y - Edge->Y0, Dx);
        if (Dy < 0)
            Numerator = -Numerator;
        X = BootQuotient((ULONG)(Numerator + 4 * abs(Dy) - 1), (ULONG)(4 * abs(Dy)));
        Raster->Crossings[X][Layer] += Dy > 0 ? 1 : -1;
        Left = min(Left, X);
        Right = max(Right, X);
    }

    for (LONG X = Left; X <= Right; ++X)
    {
        SHORT *Delta = Raster->Crossings[X];
        W0 += Delta[0];
        W1 += Delta[1];
        W2 += Delta[2];
        Delta[0] = Delta[1] = Delta[2] = 0;
        if (X < Right && (W0 || W1 || W2))
            ++Raster->Coverage[X / 4][W2 ? 2 : W1 ? 1 : 0];
    }
}

static BOOLEAN
RenderGlyph(BOOT_RASTER *Raster, FONT_BYTES Data, ULONG Length, USHORT Code,
            ULONG Size, const CM_FRAMEBUF_DEVICE_DATA *Display, PUCHAR Buffer)
{
    BOOT_OUTLINE *Shape = &Raster->Outline;
    BOOT_FONT Font;
    ULONG Index = FontOpen(&Font, Data, Length, Code);
    ULONG First = 0, Layers = 1, Bytes = Display->BitsPerPixel / 8, Stride;

    Shape->Points = Shape->Contours = Shape->Components = 0;
    if (!Index || !Size || Size > BOOT_MAX_SIZE || Bytes < 2 || Bytes > 4 ||
        !FontGlyph(&Font, Shape, Index, 0))
    {
        return FALSE;
    }

    /* Boot icons occupy a square em with no bearings outside the cell. */
    for (ULONG i = 0; i < Shape->Points; ++i)
    {
        ULONG X = Shape->X[i], Y = Shape->Y[i];
        if (X > Font.Em || Y > Font.Em)
            return FALSE;
        Shape->X[i] = BootQuotient(BootProduct(X, Size * 16) + Font.Em / 2, Font.Em);
        Shape->Y[i] = BootQuotient(BootProduct(Font.Em - Y, Size * 16) + Font.Em / 2, Font.Em);
    }

    Raster->EdgeCount = 0;
    for (ULONG i = 0; i < Shape->Contours; ++i)
    {
        BootContour(Raster, First, Shape->Ends[i]);
        First = Shape->Ends[i] + 1;
        /* Paint the two annuli and the core separately, each with
         * non-zero winding. The last layer covers the earlier ones. */
        if (Code == BOOT_EMBLEM && Shape->Contours == 5 && (i == 1 || i == 3))
        {
            Raster->LayerEnds[Layers - 1] = Raster->EdgeCount;
            ++Layers;
        }
    }

    Stride = BootProduct(Size, Bytes);
    RtlZeroMemory(Raster->Crossings, (4 * Size + 1) * sizeof(Raster->Crossings[0]));
    for (ULONG Row = 0; Row < Size; ++Row, Buffer += Stride)
    {
        PUCHAR Pixel = Buffer;

        RtlZeroMemory(Raster->Coverage, Size * sizeof(Raster->Coverage[0]));
        for (ULONG Sample = 2; Sample < 16; Sample += 4)
            BootScanLine(Raster, Row * 16 + Sample, Size, Layers);

        for (ULONG Column = 0; Column < Size; ++Column, Pixel += Bytes)
        {
            UCHAR *Hits = Raster->Coverage[Column];
            ULONG Color = 0;
            if (Layers == 3)
            {
                ULONG Red = BootProduct(Hits[0], 38) + BootProduct(Hits[1], 51) + BootProduct(Hits[2], 219);
                ULONG Green = BootProduct(Hits[0], 115) + BootProduct(Hits[1], 205) + BootProduct(Hits[2], 250);
                ULONG Blue = BootProduct(Hits[0], 235) + BootProduct(Hits[1] + Hits[2], 255);
                Color = BootPackRgb(Display, Red / 16, Green / 16, Blue / 16);
            }
            else if (Hits[0])
            {
                UCHAR Gray = (UCHAR)(BootProduct(Hits[0], 255) / 16);
                Color = BootPackRgb(Display, Gray, Gray, Gray);
            }
            BootStorePixel(Pixel, Bytes, Color);
        }
    }
    return TRUE;
}

typedef struct _BOOT_SPINNER
{
    ULONG Left, Top, Size;
    ULONG Bytes, Pitch, Stride, BufferSize;
    CM_FRAMEBUF_DEVICE_DATA Display;
} BOOT_SPINNER;

/* The display lock protects the mapping borrowed from lfbbvid. */
static BOOT_SPINNER Spinner;
static PUCHAR FrameBuffer;
static ULONG LogoOffset, LogoStride, LogoHeight, SpinnerOffset;

static BOOLEAN
SetupSpinner(BOOT_SPINNER *Ring, const CM_FRAMEBUF_DEVICE_DATA *Display, ULONG LogoBottom)
{
    ULONG Width = Display->ScreenWidth, Height = Display->ScreenHeight;
    ULONG Radius = BootQuotient(min(Width, Height), 28);
    ULONG Center;

    Ring->Bytes = Display->BitsPerPixel / 8;
    Ring->Pitch = BootProduct(Display->PixelsPerScanLine, Ring->Bytes);
    Ring->Size = 0;
    if (LogoBottom >= Height)
        return FALSE;

    Radius = min(96, min(Radius, BootQuotient(Height - LogoBottom, 3)));
    if (Radius < 8)
        return FALSE;

    /* The orbit occupies about nine tenths of the em square. */
    Ring->Size = 2 * BootQuotient(BootProduct(Radius, 10) + 8, 9);
    Ring->Left = (Width - Ring->Size) / 2;
    Center = BootQuotient(BootProduct(Height, 78), 100);
    Ring->Top = max(Center - Ring->Size / 2, LogoBottom + Radius / 2);
    Ring->Top = min(Ring->Top, Height - Ring->Size);

    Ring->Stride = BootProduct(Ring->Size, Ring->Bytes);
    Ring->BufferSize = BootProduct(Ring->Size, Ring->Stride);
    RtlCopyMemory(&Ring->Display, Display, sizeof(*Display));
    return TRUE;
}

CODE_SEG("INIT")
VOID
InbvInitializeBootGraphics(PLOADER_BOOT_GRAPHICS Graphics)
{
    ULONG Row;
    PUCHAR Source, Destination;

    if (!Graphics->FrameBuffer ||
        Graphics->Width > Graphics->Display.ScreenWidth ||
        Graphics->Height > Graphics->Display.ScreenHeight ||
        Graphics->Left > Graphics->Display.ScreenWidth - Graphics->Width ||
        Graphics->Top > Graphics->Display.ScreenHeight - Graphics->Height)
    {
        return;
    }

    SetupSpinner(&Spinner, &Graphics->Display, Graphics->Top + Graphics->Height);
    if (Graphics->UseFallbackEmblem && Graphics->Width == Graphics->Height)
    {
        BOOT_RASTER *Raster = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Raster), 'vbnI');
        if (Raster)
        {
            /* Leave the loader image intact if the glyph cannot be decoded. */
            RenderGlyph(Raster, BootSpinFont, sizeof(BootSpinFont), BOOT_EMBLEM,
                        Graphics->Width, &Graphics->Display, Graphics->Pixels);
            ExFreePoolWithTag(Raster, 'vbnI');
        }
    }

    InbvAcquireLock();
    if (InbvGetDisplayState() == INBV_DISPLAY_STATE_OWNED)
    {
        FrameBuffer = Graphics->FrameBuffer;
        LogoOffset = BootProduct(Graphics->Top, Spinner.Pitch) +
                     BootProduct(Graphics->Left, Spinner.Bytes);
        LogoStride = BootProduct(Graphics->Width, Spinner.Bytes);
        LogoHeight = Graphics->Height;
        SpinnerOffset = BootProduct(Spinner.Top, Spinner.Pitch) + BootProduct(Spinner.Left, Spinner.Bytes);

        /* The loader heap is reclaimed before FinalizeBootLogo. Keep only
         * the geometry and restore the image from the loader copy now. */
        Source = Graphics->Pixels;
        Destination = FrameBuffer + LogoOffset;
        for (Row = 0; Row < LogoHeight; ++Row)
        {
            RtlCopyMemory(Destination, Source, LogoStride);
            Source += LogoStride;
            Destination += Spinner.Pitch;
        }
    }
    Graphics->FrameBuffer = NULL;
    InbvReleaseLock();
}

BOOLEAN
InbvBootGraphicsActive(VOID)
{
    return FrameBuffer != NULL;
}

/* Called with the display lock held, before transferring ownership. */
VOID
InbvStopBootGraphics(VOID)
{
    ULONG Row;

    if (FrameBuffer && InbvGetDisplayState() == INBV_DISPLAY_STATE_OWNED)
    {
        PUCHAR Destination = FrameBuffer + LogoOffset;
        for (Row = 0; Row < LogoHeight; ++Row, Destination += Spinner.Pitch)
            RtlZeroMemory(Destination, LogoStride);

        Destination = FrameBuffer + SpinnerOffset;
        for (Row = 0; Row < Spinner.Size; ++Row, Destination += Spinner.Pitch)
            RtlZeroMemory(Destination, Spinner.Stride);
    }
    FrameBuffer = NULL;
}

VOID
InbvAnimateBootGraphics(VOID)
{
    LARGE_INTEGER Delay;
    ULONGLONG Deadline, Now;
    ULONG Frame = 0;
    BOOT_RASTER *Raster;
    PUCHAR Source, Destination;

    if (!Spinner.Size)
        return;

    Raster = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Raster) + Spinner.BufferSize, 'vbnI');
    if (!Raster)
        return;

#ifdef CONFIG_SMP
    /* The system process may still have its initial boot-CPU affinity. */
    KeSetSystemAffinityThread(KeActiveProcessors);
#endif

    Deadline = KeQueryInterruptTime();
    for (;;)
    {
        Source = (PUCHAR)(Raster + 1);
        if (!RenderGlyph(Raster, BootSpinFont, sizeof(BootSpinFont), BOOT_FIRST_FRAME + Frame,
                         Spinner.Size, &Spinner.Display, Source))
        {
            break;
        }

        InbvAcquireLock();
        if (!FrameBuffer || InbvGetDisplayState() != INBV_DISPLAY_STATE_OWNED)
        {
            InbvReleaseLock();
            break;
        }

        Destination = FrameBuffer + SpinnerOffset;
        for (ULONG Row = 0; Row < Spinner.Size; ++Row)
        {
            RtlCopyMemory(Destination, Source, Spinner.Stride);
            Source += Spinner.Stride;
            Destination += Spinner.Pitch;
        }
        InbvReleaseLock();

        if (++Frame == BOOT_FRAME_COUNT)
            Frame = 0;

        /* Account for drawing time without skipping glyphs or issuing
         * a burst of updates after the boot thread was descheduled. */
        Deadline += BOOT_FRAME_TIME;
        Now = KeQueryInterruptTime();
        if (Deadline <= Now)
            Deadline = Now + BOOT_FRAME_TIME;
        Delay.QuadPart = -(LONGLONG)(Deadline - Now);
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
#ifdef CONFIG_SMP
    KeRevertToUserAffinityThread();
#endif
    ExFreePoolWithTag(Raster, 'vbnI');
}
