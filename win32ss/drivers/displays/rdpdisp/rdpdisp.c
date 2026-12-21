/* SPDX-License-Identifier: GPL-2.0-or-later
 * A memory-only session display. All drawing is performed by GDI.
 */
#include <stdarg.h>
#include <windef.h>
#include <wingdi.h>
#include <winddi.h>
#include <string.h>
#include "rdpdisp.h"

#define COLUMNS (RDP_MAX_WIDTH / RDP_TILE_WIDTH)
#define ROWS ((RDP_MAX_HEIGHT + RDP_TILE_HEIGHT - 1) / RDP_TILE_HEIGHT)
#define DISPLAY_HOOKS (HOOK_BITBLT | HOOK_COPYBITS | HOOK_PAINT | HOOK_LINETO | \
                       HOOK_STRETCHBLTROP | HOOK_ALPHABLEND | HOOK_TRANSPARENTBLT | HOOK_GRADIENTFILL)

typedef struct _RDP_DISPLAY
{
    HDEV Device;
    SIZEL Size;
    HPALETTE Palette;
    HSURF Primary, Bitmap;
    SURFOBJ *Shadow;
    ULONG Next;
    ULONG Pointer;
    USHORT HotX, HotY;
    BOOL Visible, PointerDirty;
    BYTE PointerData[RDP_POINTER_SIZE];
    BYTE Dirty[ROWS * COLUMNS];
} DISPLAY;

static SURFOBJ *
Bitmap(SURFOBJ *Surface)
{
    if (Surface && Surface->iType == STYPE_DEVICE && Surface->dhpdev &&
        Surface->dhsurf == (DHSURF)Surface->dhpdev)
        return ((DISPLAY *)Surface->dhpdev)->Shadow;
    return Surface;
}

static BOOL
Changed(SURFOBJ *Dest, RECTL *Rect, CLIPOBJ *Clip, BOOL Result)
{
    DISPLAY *Display;
    LONG x, y;
    RECTL r;

    if (!Result || Dest->iType != STYPE_DEVICE)
        return Result;
    Display = (DISPLAY *)Dest->dhpdev;
    r.left = max(0, min(Rect->left, Rect->right));
    r.top = max(0, min(Rect->top, Rect->bottom));
    r.right = min(Display->Size.cx, max(Rect->left, Rect->right));
    r.bottom = min(Display->Size.cy, max(Rect->top, Rect->bottom));
    if (Clip && Clip->iDComplexity != DC_TRIVIAL)
    {
        r.left = max(r.left, Clip->rclBounds.left);
        r.top = max(r.top, Clip->rclBounds.top);
        r.right = min(r.right, Clip->rclBounds.right);
        r.bottom = min(r.bottom, Clip->rclBounds.bottom);
    }
    for (y = r.top / RDP_TILE_HEIGHT; y * RDP_TILE_HEIGHT < r.bottom; ++y)
        for (x = r.left / RDP_TILE_WIDTH; x * RDP_TILE_WIDTH < r.right; ++x)
            Display->Dirty[y * COLUMNS + x] = 1;
    return Result;
}

DHPDEV APIENTRY
DrvEnablePDEV(DEVMODEW *Mode, LPWSTR Address, ULONG Count, HSURF *Patterns,
              ULONG CapsSize, ULONG *Caps, ULONG InfoSize, DEVINFO *Info,
              HDEV Device, LPWSTR Name, HANDLE Driver)
{
    GDIINFO *Gdi = (GDIINFO *)Caps;
    DISPLAY *Display;

    if (!Mode || !Mode->dmPelsWidth || !Mode->dmPelsHeight ||
        Mode->dmPelsWidth > RDP_MAX_WIDTH || Mode->dmPelsHeight > RDP_MAX_HEIGHT ||
        CapsSize < sizeof(*Gdi) || InfoSize < sizeof(*Info))
        return NULL;
    Display = EngAllocMem(FL_ZERO_MEMORY, sizeof(*Display), 'pDsT');
    if (!Display)
        return NULL;
    Display->Palette = EngCreatePalette(PAL_BITFIELDS, 0, NULL, 0xff0000, 0xff00, 0xff);
    if (!Display->Palette)
    {
        EngFreeMem(Display);
        return NULL;
    }
    Display->Size.cx = Mode->dmPelsWidth;
    Display->Size.cy = Mode->dmPelsHeight;
    memset(Gdi, 0, sizeof(*Gdi));
    memset(Info, 0, sizeof(*Info));
    Gdi->ulVersion = GDI_DRIVER_VERSION;
    Gdi->ulTechnology = DT_RASDISPLAY;
    Gdi->ulHorzRes = Gdi->ulPanningHorzRes = Display->Size.cx;
    Gdi->ulVertRes = Gdi->ulPanningVertRes = Display->Size.cy;
    Gdi->ulHorzSize = Display->Size.cx * 254 / 960;
    Gdi->ulVertSize = Display->Size.cy * 254 / 960;
    Gdi->szlPhysSize = Display->Size;
    Gdi->cBitsPixel = 32;
    Gdi->cPlanes = Gdi->ulBltAlignment = 1;
    Gdi->ulNumColors = (ULONG)-1;
    Gdi->ulLogPixelsX = Gdi->ulLogPixelsY = 96;
    Gdi->ulDACRed = Gdi->ulDACGreen = Gdi->ulDACBlue = 8;
    Gdi->ulVRefresh = 60;
    Gdi->ulAspectX = Gdi->ulAspectY = 36;
    Gdi->ulAspectXY = 51;
    Gdi->xStyleStep = Gdi->yStyleStep = 1;
    Gdi->denStyleStep = 3;
    Gdi->flTextCaps = TC_RA_ABLE;
    Info->hpalDefault = Display->Palette;
    Info->iDitherFormat = BMF_32BPP;
    return (DHPDEV)Display;
}

VOID APIENTRY DrvCompletePDEV(DHPDEV Handle, HDEV Device)
{
    ((DISPLAY *)Handle)->Device = Device;
}

VOID APIENTRY DrvDisablePDEV(DHPDEV Handle)
{
    DISPLAY *Display = (DISPLAY *)Handle;
    EngDeletePalette(Display->Palette);
    EngFreeMem(Display);
}

BOOL APIENTRY DrvAssertMode(DHPDEV Handle, BOOL Enable)
{
    return TRUE;
}

VOID APIENTRY DrvDisableSurface(DHPDEV Handle)
{
    DISPLAY *Display = (DISPLAY *)Handle;
    if (Display->Primary)
        EngDeleteSurface(Display->Primary);
    if (Display->Shadow)
        EngUnlockSurface(Display->Shadow);
    if (Display->Bitmap)
        EngDeleteSurface(Display->Bitmap);
    Display->Primary = Display->Bitmap = NULL;
    Display->Shadow = NULL;
}

HSURF APIENTRY DrvEnableSurface(DHPDEV Handle)
{
    DISPLAY *Display = (DISPLAY *)Handle;
    Display->Bitmap = (HSURF)EngCreateBitmap(Display->Size, 0, BMF_32BPP, BMF_TOPDOWN, NULL);
    if (!Display->Bitmap || !EngAssociateSurface(Display->Bitmap, Display->Device, 0))
        goto Failed;
    Display->Shadow = EngLockSurface(Display->Bitmap);
    if (!Display->Shadow)
        goto Failed;
    Display->Primary = EngCreateDeviceSurface((DHSURF)Display, Display->Size, BMF_32BPP);
    if (!Display->Primary || !EngAssociateSurface(Display->Primary, Display->Device, DISPLAY_HOOKS))
        goto Failed;
    memset(Display->Dirty, 1, sizeof(Display->Dirty));
    return Display->Primary;
Failed:
    DrvDisableSurface(Handle);
    return NULL;
}

/* The client composites the pointer over the shadow bitmap. */
VOID APIENTRY
DrvMovePointer(SURFOBJ *Surface, LONG X, LONG Y, RECTL *Exclude)
{
    DISPLAY *Display = (DISPLAY *)Surface->dhpdev;
    BOOL Visible = (X >= 0);
    if (Display->Visible != Visible)
    {
        Display->Visible = Visible;
        Display->PointerDirty = TRUE;
    }
}

ULONG APIENTRY
DrvSetPointerShape(SURFOBJ *Surface, SURFOBJ *Mask, SURFOBJ *Color, XLATEOBJ *Xlate,
                   LONG HotX, LONG HotY, LONG X, LONG Y, RECTL *Exclude, FLONG Flags)
{
    DISPLAY *Display = (DISPLAY *)Surface->dhpdev;
    SURFOBJ *Source = Color ? Color : Mask;
    BYTE *And = Display->PointerData + 32 * 32 * 3;
    LONG x, y, width, height;

    Display->PointerDirty = TRUE;
    Display->Pointer = RDP_POINTER_DEFAULT;
    Display->Visible = X >= 0 && Source;
    if (!Source)
        return SPS_ACCEPT_NOEXCLUDE;
    width = Source->sizlBitmap.cx;
    height = Source->sizlBitmap.cy / (Color ? 1 : 2);
    if (width <= 0 || height <= 0 || width > 32 || height > 32 ||
        HotX < 0 || HotX >= width || HotY < 0 || HotY >= height ||
        (Color && (!Color->pvScan0 || (Color->iBitmapFormat != BMF_32BPP &&
                                      Color->iBitmapFormat != BMF_24BPP))) ||
        (Mask && (!Mask->pvScan0 || Mask->iBitmapFormat != BMF_1BPP ||
                  Mask->sizlBitmap.cx < width || Mask->sizlBitmap.cy < height)) ||
        (!Mask && (!(Flags & SPS_ALPHA) || Color->iBitmapFormat != BMF_32BPP)))
        return SPS_ACCEPT_NOEXCLUDE;

    memset(Display->PointerData, 0, 32 * 32 * 3);
    memset(And, 0xff, 32 * 4);
    for (y = 0; y < height; ++y)
    {
        BYTE *mask = Mask ? (BYTE *)Mask->pvScan0 + y * Mask->lDelta : NULL;
        BYTE *color = Color ? (BYTE *)Color->pvScan0 + y * Color->lDelta : NULL;
        for (x = 0; x < width; ++x)
        {
            BYTE *pixel = Display->PointerData + ((31 - y) * 32 + x) * 3;
            BYTE bit = 0x80 >> (x & 7);
            if (mask ? !(mask[x / 8] & bit) : color[x * 4 + 3] >= 128)
                And[(31 - y) * 4 + x / 8] &= ~bit;
            if (color)
            {
                if (mask || color[x * 4 + 3] >= 128)
                    memcpy(pixel, color + x * (Color->iBitmapFormat == BMF_32BPP ? 4 : 3), 3);
            }
            else if (mask[height * Mask->lDelta + x / 8] & bit)
                memset(pixel, 0xff, 3);
        }
    }
    Display->Pointer = RDP_POINTER_COLOR;
    Display->HotX = HotX;
    Display->HotY = HotY;
    return SPS_ACCEPT_NOEXCLUDE;
}

/* NtGdiExtEscape holds the PDEV lock and supplies a captured output buffer. */
ULONG APIENTRY
DrvEscape(SURFOBJ *Surface, ULONG Code, ULONG InSize, PVOID In, ULONG OutSize, PVOID Out)
{
    DISPLAY *Display = (DISPLAY *)Surface->dhpdev;
    RDP_TILE *Tile = Out;
    ULONG i, x, y, row, index;
    BYTE *Source;

    if (!Display || Surface->hsurf != Display->Primary)
        return 0;
    if (Code == RDP_INVALIDATE)
    {
        Display->PointerDirty = TRUE;
        memset(Display->Dirty, 1, sizeof(Display->Dirty));
        return 1;
    }
    if (Code != RDP_READ_TILE || !Out || OutSize != sizeof(*Tile))
        return 0;

    if (Display->PointerDirty)
    {
        Display->PointerDirty = FALSE;
        Tile->Pointer = Display->Visible ? Display->Pointer : RDP_POINTER_HIDDEN;
        if (Tile->Pointer == RDP_POINTER_COLOR)
        {
            Tile->X = Display->HotX;
            Tile->Y = Display->HotY;
            memcpy(Tile->Pixels, Display->PointerData, sizeof(Display->PointerData));
        }
        return 1;
    }
    for (i = 0; i < sizeof(Display->Dirty); ++i)
    {
        index = Display->Next;
        Display->Next = (index + 1) % sizeof(Display->Dirty);
        if (!Display->Dirty[index])
            continue;
        Display->Dirty[index] = 0;
        x = (index % COLUMNS) * RDP_TILE_WIDTH;
        y = (index / COLUMNS) * RDP_TILE_HEIGHT;
        if (x >= (ULONG)Display->Size.cx || y >= (ULONG)Display->Size.cy)
            continue;
        Tile->X = x;
        Tile->Y = y;
        Tile->Width = min(RDP_TILE_WIDTH, Display->Size.cx - x);
        Tile->Height = min(RDP_TILE_HEIGHT, Display->Size.cy - y);
        Source = (BYTE *)Display->Shadow->pvScan0 + y * Display->Shadow->lDelta + x * 4;
        for (row = 0; row < Tile->Height; ++row)
        {
            memcpy(&Tile->Pixels[row * Tile->Width], Source, Tile->Width * 4);
            Source += Display->Shadow->lDelta;
        }
        return 1;
    }
    return 0;
}

BOOL APIENTRY
DrvBitBlt(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip, XLATEOBJ *Xlate,
          RECTL *Rect, POINTL *From, POINTL *MaskAt, BRUSHOBJ *Brush, POINTL *At, ROP4 Rop)
{
    return Changed(Dst, Rect, Clip, EngBitBlt(Bitmap(Dst), Bitmap(Src), Bitmap(Mask),
                   Clip, Xlate, Rect, From, MaskAt, Brush, At, Rop));
}

BOOL APIENTRY
DrvCopyBits(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate, RECTL *Rect, POINTL *From)
{
    return Changed(Dst, Rect, Clip, EngCopyBits(Bitmap(Dst), Bitmap(Src), Clip, Xlate, Rect, From));
}

BOOL APIENTRY
DrvPaint(SURFOBJ *Dst, CLIPOBJ *Clip, BRUSHOBJ *Brush, POINTL *At, MIX Mix)
{
    return Changed(Dst, &Clip->rclBounds, Clip, EngPaint(Bitmap(Dst), Clip, Brush, At, Mix));
}

BOOL APIENTRY
DrvLineTo(SURFOBJ *Dst, CLIPOBJ *Clip, BRUSHOBJ *Brush, LONG x, LONG y, LONG x2, LONG y2,
          RECTL *Bounds, MIX Mix)
{
    RECTL Rect = *Bounds;
    if (Rect.right == x && x < RDP_MAX_WIDTH) ++Rect.right;
    if (Rect.bottom == y && y < RDP_MAX_HEIGHT) ++Rect.bottom;
    return Changed(Dst, &Rect, Clip, EngLineTo(Bitmap(Dst), Clip, Brush, x, y, x2, y2, Bounds, Mix));
}

BOOL APIENTRY
DrvStretchBltROP(SURFOBJ *Dst, SURFOBJ *Src, SURFOBJ *Mask, CLIPOBJ *Clip, XLATEOBJ *Xlate,
                 COLORADJUSTMENT *Color, POINTL *Origin, RECTL *Rect, RECTL *Source, POINTL *MaskAt,
                 ULONG Mode, BRUSHOBJ *Brush, DWORD Rop)
{
    RECTL Target = *Rect;
    return Changed(Dst, Rect, Clip, EngStretchBltROP(Bitmap(Dst), Bitmap(Src), Bitmap(Mask),
                   Clip, Xlate, Color, Origin, &Target, Source, MaskAt, Mode, Brush, Rop));
}

BOOL APIENTRY
DrvAlphaBlend(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
              RECTL *Rect, RECTL *Source, BLENDOBJ *Blend)
{
    return Changed(Dst, Rect, Clip, EngAlphaBlend(Bitmap(Dst), Bitmap(Src), Clip, Xlate,
                   Rect, Source, Blend));
}

BOOL APIENTRY
DrvTransparentBlt(SURFOBJ *Dst, SURFOBJ *Src, CLIPOBJ *Clip, XLATEOBJ *Xlate,
                  RECTL *Rect, RECTL *Source, ULONG Color, ULONG Reserved)
{
    return Changed(Dst, Rect, Clip, EngTransparentBlt(Bitmap(Dst), Bitmap(Src), Clip, Xlate,
                   Rect, Source, Color, Reserved));
}

BOOL APIENTRY
DrvGradientFill(SURFOBJ *Dst, CLIPOBJ *Clip, XLATEOBJ *Xlate, TRIVERTEX *Vertices,
                ULONG Count, PVOID Mesh, ULONG MeshCount, RECTL *Rect, POINTL *Origin, ULONG Mode)
{
    return Changed(Dst, Rect, Clip, EngGradientFill(Bitmap(Dst), Clip, Xlate, Vertices,
                   Count, Mesh, MeshCount, Rect, Origin, Mode));
}

#define DDI(Name) {INDEX_Drv##Name, (PFN)Drv##Name}
static DRVFN Functions[] =
{
    DDI(EnablePDEV), DDI(CompletePDEV), DDI(DisablePDEV), DDI(AssertMode),
    DDI(EnableSurface), DDI(DisableSurface), DDI(Escape), DDI(BitBlt), DDI(CopyBits),
    DDI(Paint), DDI(LineTo), DDI(StretchBltROP), DDI(AlphaBlend), DDI(TransparentBlt),
    DDI(GradientFill), DDI(MovePointer), DDI(SetPointerShape)
};

BOOL APIENTRY DrvEnableDriver(ULONG Version, ULONG Size, DRVENABLEDATA *Data)
{
    if (Size < sizeof(*Data))
        return FALSE;
    Data->iDriverVersion = GDI_DRIVER_VERSION;
    Data->c = sizeof(Functions) / sizeof(Functions[0]);
    Data->pdrvfn = Functions;
    return TRUE;
}
