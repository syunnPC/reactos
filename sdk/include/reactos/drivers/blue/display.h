/*
 * PROJECT:     ReactOS Boot Display
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Exclusive pixel output on the boot console device
 */

#pragma once

#define IOCTL_BOOT_DISPLAY_ACQUIRE CTL_CODE(FILE_DEVICE_SCREEN, 0x850, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_BOOT_DISPLAY_UPDATE CTL_CODE(FILE_DEVICE_SCREEN, 0x851, METHOD_IN_DIRECT, FILE_WRITE_ACCESS)

typedef struct _BOOT_DISPLAY_INFO
{
    ULONG Width, Height;
} BOOT_DISPLAY_INFO;

/* X and Y are destination coordinates. The MDL starts at the first source
 * pixel (0x00RRGGBB) and need not include padding after the last row. */
typedef struct _BOOT_DISPLAY_UPDATE
{
    ULONG X, Y, Width, Height;
    ULONG Stride; /* Bytes between source rows. */
} BOOT_DISPLAY_UPDATE;
