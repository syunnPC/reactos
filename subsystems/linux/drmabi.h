/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux DRM ioctl wire layouts
 */

#pragma once

#ifndef _WIN64
#include <pshpack4.h>
#endif

typedef struct
{
    LONG Major, Minor, Patch;
    SIZE_T NameLength;
    PCHAR Name;
    SIZE_T DateLength;
    PCHAR Date;
    SIZE_T DescriptionLength;
    PCHAR Description;
} DRM_VERSION;

typedef struct
{
    ULONG Clock;
    USHORT Width, HStart, HEnd, HTotal, HSkew;
    USHORT Height, VStart, VEnd, VTotal, VScan;
    ULONG Refresh, Flags, Type;
    CHAR Name[32];
} DRM_MODE;

typedef struct
{
    ULONGLONG Fbs, Crtcs, Connectors, Encoders;
    ULONG FbCount, CrtcCount, ConnectorCount, EncoderCount;
    ULONG MinWidth, MaxWidth, MinHeight, MaxHeight;
} DRM_RESOURCES;

typedef struct
{
    ULONGLONG Connectors;
    ULONG Count, Id, Fb, X, Y, Gamma, Valid;
    DRM_MODE Mode;
} DRM_CRTC;

typedef struct
{
    ULONGLONG Encoders, Modes, Props, Values;
    ULONG ModeCount, PropCount, EncoderCount, Encoder, Id, Type, TypeId;
    ULONG Connection, WidthMm, HeightMm, Subpixel, Pad;
} DRM_CONNECTOR;

typedef struct
{
    ULONG Id, Type, Crtc, Possible, Clones;
} DRM_ENCODER;

typedef struct
{
    ULONGLONG Ids;
    ULONG Count;
} DRM_PLANES;

typedef struct
{
    ULONG Id, Crtc, Fb, Possible, Gamma, Count;
    ULONGLONG Formats;
} DRM_PLANE;

typedef struct
{
    ULONGLONG Props, Values;
    ULONG Count, Object, Type;
} DRM_PROPERTIES;

typedef struct
{
    ULONGLONG Values, Enums;
    ULONG Id, Flags;
    CHAR Name[32];
    ULONG Count, EnumCount;
} DRM_PROPERTY;

typedef struct
{
    ULONGLONG Value;
    ULONG Id, Object, Type;
} DRM_SET_PROPERTY;

typedef struct
{
    ULONG Height, Width, Bpp, Flags, Handle, Pitch;
    ULONGLONG Size;
} DRM_DUMB;

typedef struct
{
    ULONG Handle, Pad;
    ULONGLONG Offset;
} DRM_MAP;

typedef struct
{
    ULONG Handle, Flags;
    LONG Fd;
} DRM_PRIME;

typedef struct
{
    ULONG Id, Width, Height, Pitch, Bpp, Depth, Handle;
} DRM_FB;

typedef struct
{
    ULONG Id, Width, Height, Format, Flags;
    ULONG Handles[4], Pitches[4], Offsets[4];
    ULONGLONG Modifiers[4];
} DRM_FB2;

typedef struct
{
    ULONG Fb, Flags, Color, Count;
    ULONGLONG Clips;
} DRM_DIRTY;

typedef struct
{
    ULONG Crtc, Fb, Flags, Reserved;
    ULONGLONG Data;
} DRM_FLIP;

typedef struct
{
    ULONG Type, Sequence;
    LONG_PTR Seconds, Microseconds;
} DRM_VBLANK;

typedef struct
{
    ULONG Type, Length;
    ULONGLONG Data;
    ULONG Seconds, Microseconds, Sequence, Crtc;
} DRM_EVENT;

#ifndef _WIN64
#include <poppack.h>
#endif

C_ASSERT(sizeof(DRM_VERSION) == (sizeof(PVOID) == 8 ? 64 : 36));
C_ASSERT(sizeof(DRM_MODE) == 68);
C_ASSERT(sizeof(DRM_CRTC) == 104);
C_ASSERT(sizeof(DRM_CONNECTOR) == 80);
C_ASSERT(sizeof(DRM_PLANES) == (sizeof(PVOID) == 8 ? 16 : 12));
C_ASSERT(sizeof(DRM_PROPERTIES) == (sizeof(PVOID) == 8 ? 32 : 28));
C_ASSERT(sizeof(DRM_FB2) == (sizeof(PVOID) == 8 ? 104 : 100));
C_ASSERT(sizeof(DRM_EVENT) == 32);

#define DRM_IO(n) (0x6400U | (n))
#define DRM_RDWR(n, t) (0xc0000000U | (sizeof(t) << 16) | DRM_IO(n))
#define DRM_WRITE(n, t) (0x40000000U | (sizeof(t) << 16) | DRM_IO(n))
#define DRM_READ(n, t) (0x80000000U | (sizeof(t) << 16) | DRM_IO(n))

#define DRM_CRTC_TYPE      0xcccccccc
#define DRM_CONNECTOR_TYPE 0xc0c0c0c0
#define DRM_PLANE_TYPE     0xeeeeeeee
#define DRM_FB_TYPE        0xfbfbfbfb
#define DRM_XRGB8888       0x34325258
#define DRM_ARGB8888       0x34325241
