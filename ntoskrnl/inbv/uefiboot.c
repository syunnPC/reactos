/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Native UEFI boot animation
 */

#include <ntoskrnl.h>
#include "inbv/logo.h"
#include <drivers/bootvid/bootgraphics.h>

typedef struct _BOOT_SPINNER
{
    ULONG Left, Top, Size;
    ULONG Radius, DotRadius;
    ULONG Bytes, Pitch, Stride, BufferSize;
    ULONG Gray[256];
    PUCHAR Buffer;
} BOOT_SPINNER;

/* Only the animation thread touches Buffer. The display lock protects
 * FrameBuffer, which is borrowed from lfbbvid until display handoff. */
static BOOT_SPINNER Spinner;
static PUCHAR FrameBuffer;
static ULONG LogoOffset, LogoStride, LogoHeight, SpinnerOffset;

/* Quarter-wave samples in Q14, with 65536 units per turn. */
static LONG
BootSine(ULONG Angle)
{
    static const USHORT Sine[] =
    {
        0, 402, 804, 1205, 1606, 2006, 2404, 2801,
        3196, 3590, 3981, 4370, 4756, 5139, 5520, 5897,
        6270, 6639, 7005, 7366, 7723, 8076, 8423, 8765,
        9102, 9434, 9760, 10080, 10394, 10702, 11003, 11297,
        11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395,
        13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978,
        15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986,
        16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379,
        16384
    };
    ULONG Phase = Angle & 0x3fff;
    ULONG Index, Fraction;
    LONG Value;

    if (Angle & 0x4000)
        Phase = 0x4000 - Phase;

    Index = Phase >> 8;
    Fraction = Phase & 255;
    Value = Sine[Index];
    if (Fraction)
        Value += BootProduct(Sine[Index + 1] - Value, Fraction) / 256;
    return (Angle & 0x8000) ? -Value : Value;
}

static ULONG
BootSqrt(ULONG Square)
{
    ULONG Root = 0;

    for (ULONG Bit = 1 << 24; Bit; Bit >>= 2)
    {
        if (Square >= Root + Bit)
        {
            Square -= Root + Bit;
            Root = (Root >> 1) + Bit;
        }
        else
        {
            Root >>= 1;
        }
    }
    return Root;
}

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

    /* Q8 subpixel coordinates, with a one-pixel antialiasing fringe. */
    Ring->Radius = Radius * 256;
    Ring->DotRadius = max(320, Radius * 19);
    Ring->Size = 2 * (Radius + (Ring->DotRadius + 255) / 256 + 1);
    Ring->Left = (Width - Ring->Size) / 2;
    Center = BootQuotient(BootProduct(Height, 78), 100);
    Ring->Top = max(Center - Ring->Size / 2, LogoBottom + Radius / 2);
    Ring->Top = min(Ring->Top, Height - Ring->Size);

    Ring->Stride = BootProduct(Ring->Size, Ring->Bytes);
    Ring->BufferSize = BootProduct(Ring->Size, Ring->Stride);
    for (ULONG i = 0; i < 256; ++i)
        Ring->Gray[i] = BootPackRgb(Display, (UCHAR)i, (UCHAR)i, (UCHAR)i);

    return TRUE;
}

static VOID
DrawDot(BOOT_SPINNER *Ring, LONG CenterX, LONG CenterY, ULONG Opacity)
{
    LONG Radius = Ring->DotRadius + 128;
    LONG X, Y;

    for (Y = (CenterY - Radius) / 256; Y <= (CenterY + Radius) / 256; ++Y)
    {
        LONG Dy = Y * 256 + 128 - CenterY;
        ULONG YSquare = BootProduct(abs(Dy), abs(Dy));
        LONG Left = (CenterX - Radius) / 256;
        PUCHAR Pixel = Ring->Buffer + BootProduct(Y, Ring->Stride) + BootProduct(Left, Ring->Bytes);

        for (X = Left; X <= (CenterX + Radius) / 256; ++X, Pixel += Ring->Bytes)
        {
            LONG Dx = X * 256 + 128 - CenterX;
            LONG Distance = BootSqrt(BootProduct(abs(Dx), abs(Dx)) + YSquare);
            if (Distance < Radius)
            {
                ULONG Coverage = min(256, Radius - Distance);
                ULONG Color = Ring->Gray[BootProduct(Coverage, Opacity) >> 8];
                BootStorePixel(Pixel, Ring->Bytes, Color);
            }
        }
    }
}

static VOID
RenderSpinner(BOOT_SPINNER *Ring, ULONG Milliseconds)
{
    LONG Center = Ring->Size * 128;
    ULONG Time = Milliseconds - BootProduct(BootQuotient(Milliseconds, 3000), 3000);

    RtlZeroMemory(Ring->Buffer, Ring->BufferSize);
    for (ULONG i = 0; i < 5; ++i)
    {
        ULONG Angle = BootQuotient(Time << 16, 3000);
        ULONG Fade = min(Time, 3000 - Time);
        ULONG Opacity = BootQuotient(min(180, Fade) * 255, 180);
        LONG X, Y;

        /* Start at six o'clock. The sine term slows the train at the top
         * without a discontinuity in speed when the phase wraps. */
        Angle += BootSine(Angle) / 4;
        X = Center - (LONG)BootProduct(BootSine(Angle), Ring->Radius) / 16384;
        Y = Center + (LONG)BootProduct(BootSine(Angle + 16384), Ring->Radius) / 16384;
        DrawDot(Ring, X, Y, Opacity);
        Time = (Time < 145 ? Time + 3000 : Time) - 145;
    }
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
    ULONGLONG Start = KeQueryInterruptTime();
    PUCHAR Source, Destination;

    if (!Spinner.Size)
        return;

    Spinner.Buffer = ExAllocatePoolWithTag(NonPagedPool, Spinner.BufferSize, 'vbnI');
    if (!Spinner.Buffer)
        return;

#ifdef CONFIG_SMP
    /* The system process may still have its initial boot-CPU affinity. */
    KeSetSystemAffinityThread(KeActiveProcessors);
#endif

    Delay.QuadPart = -200000; /* 20 ms */
    for (;;)
    {
        ULONG Time = BootQuotient(KeQueryInterruptTime() - Start, 10000);
        RenderSpinner(&Spinner, Time + 900);

        InbvAcquireLock();
        if (!FrameBuffer || InbvGetDisplayState() != INBV_DISPLAY_STATE_OWNED)
        {
            InbvReleaseLock();
            break;
        }

        Source = Spinner.Buffer;
        Destination = FrameBuffer + SpinnerOffset;
        for (ULONG Row = 0; Row < Spinner.Size; ++Row)
        {
            RtlCopyMemory(Destination, Source, Spinner.Stride);
            Source += Spinner.Stride;
            Destination += Spinner.Pitch;
        }
        InbvReleaseLock();
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
#ifdef CONFIG_SMP
    KeRevertToUserAffinityThread();
#endif
    ExFreePoolWithTag(Spinner.Buffer, 'vbnI');
    Spinner.Buffer = NULL;
}
