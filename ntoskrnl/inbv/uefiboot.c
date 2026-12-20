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

#define BOOT_FIRST_FRAME 0xe052
#define BOOT_FRAME_COUNT 120
#define BOOT_FRAME_TIME 250000 /* 25 ms in 100 ns units */
#define BOOT_MAX_SIZE 128
#define BOOT_SAMPLES 8
#define BOOT_UNIT 256
#define BOOT_STEP (BOOT_UNIT / BOOT_SAMPLES)

typedef struct _BOOT_EDGE
{
    SHORT X0, X1;
    USHORT Y0, Y1;
} BOOT_EDGE;

typedef struct _BOOT_RASTER
{
    BOOT_OUTLINE Outline;
    BOOT_EDGE Edges[16 * BOOT_MAX_POINTS];
    ULONG EdgeCount;
    SHORT Crossings[BOOT_SAMPLES * BOOT_MAX_SIZE + 1];
    UCHAR Coverage[BOOT_MAX_SIZE];
} BOOT_RASTER;

/* Measure X from the em center and round ties away from it so mirrored
 * outlines have identical sample coverage, including during fades. */
static LONG
BootRoundX(LONG Value, ULONG Divisor)
{
    LONG Magnitude = BootQuotient((ULONG)abs(Value) + Divisor / 2, Divisor);
    return Value < 0 ? -Magnitude : Magnitude;
}

/* Coordinates use 1/256 pixel units. Horizontal edges never cross
 * a scanline. The other edges retain their direction for winding. */
static VOID
BootLine(BOOT_RASTER *Raster, LONG X0, LONG Y0, LONG X1, LONG Y1)
{
    BOOT_EDGE *Edge;

    if (Y0 == Y1)
        return;

    Edge = &Raster->Edges[Raster->EdgeCount++];
    Edge->X0 = (SHORT)X0;
    Edge->Y0 = (USHORT)Y0;
    Edge->X1 = (SHORT)X1;
    Edge->Y1 = (USHORT)Y1;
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
        LONG NextX = BootRoundX(256 * X0 + FontMultiply(Cx - X0, 32 * t) +
                               FontMultiply(Ax, Square), 256);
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
BootScanLine(BOOT_RASTER *Raster, LONG Y, ULONG Size)
{
    LONG Left = BOOT_SAMPLES * Size, Right = 0;
    LONG Winding = 0;

    for (ULONG i = 0; i < Raster->EdgeCount; ++i)
    {
        const BOOT_EDGE *Edge = &Raster->Edges[i];
        LONG X, Dx, Dy, Numerator;

        if ((Edge->Y0 > Y) == (Edge->Y1 > Y))
            continue;

        Dx = Edge->X1 - Edge->X0;
        Dy = Edge->Y1 - Edge->Y0;
        /* Round the intersection to the nearest sample boundary.
         * The em spans at most 32768 units, so products fit in LONG. */
        Numerator = FontMultiply(Edge->X0, Dy) + FontMultiply(Y - Edge->Y0, Dx);
        if (Dy < 0)
            Numerator = -Numerator;
        X = BOOT_SAMPLES * Size / 2 + BootRoundX(Numerator, BOOT_STEP * abs(Dy));
        Raster->Crossings[X] += Dy > 0 ? 1 : -1;
        Left = min(Left, X);
        Right = max(Right, X);
    }

    for (LONG X = Left; X <= Right; ++X)
    {
        Winding += Raster->Crossings[X];
        Raster->Crossings[X] = 0;
        if (X < Right && Winding)
            ++Raster->Coverage[X / BOOT_SAMPLES];
    }
}

static BOOLEAN
BootLayer(BOOT_RASTER *Raster, const BOOT_FONT *Font, const BOOT_LAYER *Layer,
          ULONG Size, PUCHAR Buffer)
{
    BOOT_OUTLINE *Shape = &Raster->Outline;
    ULONG First = 0, Top = Size, Bottom = 0;

    Shape->Points = Shape->Contours = Shape->Components = 0;
    if (!FontGlyph(Font, Shape, Layer->Glyph, 0))
        return FALSE;

    /* Boot icons occupy a square em with no bearings outside the cell. */
    for (ULONG i = 0; i < Shape->Points; ++i)
    {
        ULONG X = Shape->X[i], Y = Shape->Y[i];
        if (X > Font->Em || Y > Font->Em)
            return FALSE;
        Shape->X[i] = BootRoundX(FontMultiply(2 * (LONG)X - (LONG)Font->Em,
                                              Size * (BOOT_UNIT / 2)), Font->Em);
        Y = BootQuotient(BootProduct(Font->Em - Y, Size * BOOT_UNIT) + Font->Em / 2, Font->Em);
        Shape->Y[i] = Y;
        Top = min(Top, Y / BOOT_UNIT);
        Bottom = max(Bottom, (Y + BOOT_UNIT - 1) / BOOT_UNIT);
    }

    Raster->EdgeCount = 0;
    for (ULONG i = 0; i < Shape->Contours; ++i)
    {
        BootContour(Raster, First, Shape->Ends[i]);
        First = Shape->Ends[i] + 1;
    }

    Buffer += BootProduct(Top, Size);
    for (ULONG Row = Top; Row < Bottom; ++Row, Buffer += Size)
    {
        RtlZeroMemory(Raster->Coverage, Size);
        for (ULONG Sample = BOOT_STEP / 2; Sample < BOOT_UNIT; Sample += BOOT_STEP)
            BootScanLine(Raster, Row * BOOT_UNIT + Sample, Size);

        for (ULONG Column = 0; Column < Size; ++Column)
        {
            ULONG Coverage = Raster->Coverage[Column];
            if (Coverage)
            {
                /* White over black in linear light: dst + (1 - dst) * src. */
                ULONG Alpha = BootProduct(Coverage, Layer->Alpha);
                ULONG Scale = BOOT_SAMPLES * BOOT_SAMPLES * 255;
                Buffer[Column] += BootQuotient(BootProduct(255 - Buffer[Column], Alpha) +
                                               Scale / 2, Scale);
            }
        }
    }
    return TRUE;
}

/* IEC 61966-2-1 transfer function, rounded to the nearest byte. */
static const UCHAR BootLinearToSrgb[256] =
{
      0,  13,  22,  28,  34,  38,  42,  46,  50,  53,  56,  59,  61,  64,  66,  69,
     71,  73,  75,  77,  79,  81,  83,  85,  86,  88,  90,  92,  93,  95,  96,  98,
     99, 101, 102, 104, 105, 106, 108, 109, 110, 112, 113, 114, 115, 117, 118, 119,
    120, 121, 122, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136,
    137, 138, 139, 140, 141, 142, 143, 144, 145, 146, 147, 148, 148, 149, 150, 151,
    152, 153, 154, 155, 155, 156, 157, 158, 159, 159, 160, 161, 162, 163, 163, 164,
    165, 166, 167, 167, 168, 169, 170, 170, 171, 172, 173, 173, 174, 175, 175, 176,
    177, 178, 178, 179, 180, 180, 181, 182, 182, 183, 184, 185, 185, 186, 187, 187,
    188, 189, 189, 190, 190, 191, 192, 192, 193, 194, 194, 195, 196, 196, 197, 197,
    198, 199, 199, 200, 200, 201, 202, 202, 203, 203, 204, 205, 205, 206, 206, 207,
    208, 208, 209, 209, 210, 210, 211, 212, 212, 213, 213, 214, 214, 215, 215, 216,
    216, 217, 218, 218, 219, 219, 220, 220, 221, 221, 222, 222, 223, 223, 224, 224,
    225, 226, 226, 227, 227, 228, 228, 229, 229, 230, 230, 231, 231, 232, 232, 233,
    233, 234, 234, 235, 235, 236, 236, 237, 237, 238, 238, 238, 239, 239, 240, 240,
    241, 241, 242, 242, 243, 243, 244, 244, 245, 245, 246, 246, 246, 247, 247, 248,
    248, 249, 249, 250, 250, 251, 251, 251, 252, 252, 253, 253, 254, 254, 255, 255,
};

static BOOLEAN
RenderGlyph(BOOT_RASTER *Raster, FONT_BYTES Data, ULONG Length, USHORT Code,
            ULONG Size, const CM_FRAMEBUF_DEVICE_DATA *Display, PUCHAR Buffer)
{
    BOOT_FONT Font;
    BOOT_LAYER Layers[BOOT_MAX_LAYERS];
    ULONG Index = FontOpen(&Font, Data, Length, Code);
    ULONG Count, Pixels, Bytes = Display->BitsPerPixel / 8;
    PUCHAR Pixel;

    if (!Index || Index >= Font.Glyphs || !Size || Size > BOOT_MAX_SIZE || Bytes < 2 || Bytes > 4)
        return FALSE;

    Count = FontLayers(Data, Length, Index, Font.Glyphs, Layers);
    if (!Count)
    {
        Layers[0].Glyph = (USHORT)Index;
        Layers[0].Alpha = 255;
        Count = 1;
    }

    /* Accumulate one byte per pixel, then expand in place from the end. */
    Pixels = BootProduct(Size, Size);
    RtlZeroMemory(Buffer, Pixels);
    RtlZeroMemory(Raster->Crossings, (BOOT_SAMPLES * Size + 1) * sizeof(Raster->Crossings[0]));
    for (ULONG i = 0; i < Count; ++i)
    {
        if (!BootLayer(Raster, &Font, &Layers[i], Size, Buffer))
            return FALSE;
    }

    Pixel = Buffer + BootProduct(Pixels, Bytes);
    while (Pixels)
    {
        UCHAR Gray = BootLinearToSrgb[Buffer[--Pixels]];
        Pixel -= Bytes;
        BootStorePixel(Pixel, Bytes, Gray ? BootPackRgb(Display, Gray, Gray, Gray) : 0);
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
    ULONG Radius = BootQuotient(min(Width, Height), 24);
    ULONG Center;

    Ring->Bytes = Display->BitsPerPixel / 8;
    Ring->Pitch = BootProduct(Display->PixelsPerScanLine, Ring->Bytes);
    Ring->Size = 0;
    if (LogoBottom >= Height)
        return FALSE;

    Radius = min(52, max(18, Radius));
    Radius = min(Radius, min(Width / 2, BootQuotient(Height - LogoBottom, 3)));
    if (Radius < 8)
        return FALSE;

    Ring->Size = 2 * Radius;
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
