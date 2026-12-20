/*
 * PROJECT:     ReactOS Boot Video
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Native framebuffer pixels and UEFI boot image handoff
 */

#pragma once

#include <drivers/bootvid/framebuf.h>

/* The loader stores a clipped, rotated, tightly packed image in display
 * format. lfbbvid supplies its mapping only for the duration of boot. */
typedef struct _LOADER_BOOT_GRAPHICS
{
    CM_FRAMEBUF_DEVICE_DATA Display;
    PUCHAR FrameBuffer;
    ULONG Left, Top, Width, Height;
    ULONG UseFallbackEmblem;
    UCHAR Pixels[ANYSIZE_ARRAY];
} LOADER_BOOT_GRAPHICS, *PLOADER_BOOT_GRAPHICS;

/* IA-64 integer multiply and reciprocal instructions use the FP register
 * file. Keep the kernel renderer in general registers even on that target. */
#if defined(_M_IA64) && defined(_NTOSKRNL_)
static ULONGLONG
BootProduct(ULONGLONG Value, ULONG Factor)
{
    ULONGLONG Result = 0;

    while (Factor)
    {
        if (Factor & 1)
            Result += Value;
        Value <<= 1;
        Factor >>= 1;
    }
    return Result;
}

static ULONG
BootQuotient(ULONGLONG Value, ULONG Divisor)
{
    ULONGLONG Result = 0, Bit = 1, Shifted = Divisor;

    while (Shifted <= (Value >> 1))
    {
        Shifted <<= 1;
        Bit <<= 1;
    }
    while (Bit)
    {
        if (Value >= Shifted)
        {
            Value -= Shifted;
            Result |= Bit;
        }
        Shifted >>= 1;
        Bit >>= 1;
    }
    return (ULONG)Result;
}
#else
#define BootProduct(Value, Factor) ((Value) * (Factor))
#define BootQuotient(Value, Divisor) ((ULONG)((Value) / (Divisor)))
#endif

static inline ULONG
BootPackChannel(UCHAR Value, ULONG Mask)
{
    ULONG Bit, Result = 0, Range = 0;

    /* Scale to the channel precision, then scatter into the selected bits. */
    for (Bit = Mask; Bit; Bit &= Bit - 1)
        Range = (Range << 1) | 1;
    Range = BootQuotient(BootProduct((ULONGLONG)Range, Value) + 127, 255);
    while (Range)
    {
        if (Range & 1)
            Result |= Mask & (0u - Mask);
        Mask &= Mask - 1;
        Range >>= 1;
    }
    return Result;
}

static inline ULONG
BootPackRgb(const CM_FRAMEBUF_DEVICE_DATA *Display, UCHAR Red, UCHAR Green, UCHAR Blue)
{
    if (Display->PixelMasks.RedMask == 0xff0000 &&
        Display->PixelMasks.GreenMask == 0xff00 &&
        Display->PixelMasks.BlueMask == 0xff)
    {
        return (Red << 16) | (Green << 8) | Blue;
    }

    return BootPackChannel(Red, Display->PixelMasks.RedMask) |
           BootPackChannel(Green, Display->PixelMasks.GreenMask) |
           BootPackChannel(Blue, Display->PixelMasks.BlueMask);
}

static inline VOID
BootStorePixel(PUCHAR Pixel, ULONG Bytes, ULONG Value)
{
    if (Bytes == 4)
    {
        *(PULONG)Pixel = Value;
    }
    else if (Bytes == 2)
    {
        *(PUSHORT)Pixel = (USHORT)Value;
    }
    else
    {
        Pixel[0] = (UCHAR)Value;
        Pixel[1] = (UCHAR)(Value >> 8);
        Pixel[2] = (UCHAR)(Value >> 16);
    }
}
