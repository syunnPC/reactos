/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define RDP_READ_TILE 0x5250
#define RDP_INVALIDATE 0x5251
#define RDP_TILE_WIDTH 64
#define RDP_TILE_HEIGHT 32
#define RDP_MAX_WIDTH 4096
#define RDP_MAX_HEIGHT 2160

/* Color pointers have fixed 32x32 bottom-up XOR (BGR) and AND masks. */
#define RDP_POINTER_COLOR 1
#define RDP_POINTER_HIDDEN 2
#define RDP_POINTER_DEFAULT 3
#define RDP_POINTER_SIZE (32 * 32 * 3 + 32 * 4)

typedef struct _RDP_TILE
{
    USHORT X, Y, Width, Height;
    ULONG Pointer;
    ULONG Pixels[RDP_TILE_WIDTH * RDP_TILE_HEIGHT];
} RDP_TILE;
