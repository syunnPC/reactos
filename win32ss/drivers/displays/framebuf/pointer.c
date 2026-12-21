/*
 * ReactOS Generic Framebuffer display driver
 *
 * Copyright (C) 2004 Filip Navara
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "framebuf.h"

#define POINTER_SIZE 64
#define POINTER_BYTES (POINTER_SIZE * POINTER_SIZE * sizeof(ULONG))
#define POINTER_HEADER FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels)

VOID
IntEnablePointer(PPDEV ppdev)
{
   VIDEO_POINTER_CAPABILITIES Caps;
   ULONG Returned;

   if (ppdev->BitsPerPixel != 32 ||
       EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES,
                          NULL, 0, &Caps, sizeof(Caps), &Returned) ||
       Returned < sizeof(Caps))
      return;

   /* Only use a dedicated 64x64, four-byte-per-pixel color plane. */
   if ((Caps.Flags & VIDEO_MODE_COLOR_POINTER) &&
       Caps.MaxWidth == POINTER_SIZE && Caps.MaxHeight == POINTER_SIZE &&
       Caps.HWPtrBitmapEnd >= Caps.HWPtrBitmapStart &&
       Caps.HWPtrBitmapEnd - Caps.HWPtrBitmapStart == POINTER_BYTES - 1)
   {
      ppdev->Pointer = EngAllocMem(FL_ZERO_MEMORY, POINTER_HEADER + POINTER_BYTES, ALLOC_TAG);
   }
}

VOID
IntDisablePointer(PPDEV ppdev)
{
   ULONG Returned;

   if (ppdev->Pointer)
   {
      if (ppdev->Pointer->Enable)
         EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_DISABLE_POINTER,
                            NULL, 0, NULL, 0, &Returned);
      EngFreeMem(ppdev->Pointer);
      ppdev->Pointer = NULL;
   }
}

BOOL
IntRestorePointer(PPDEV ppdev)
{
   PVIDEO_POINTER_ATTRIBUTES Attr = ppdev->Pointer;
   ULONG Returned;

   return !Attr || !Attr->Width ||
          !EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_POINTER_ATTR,
                              Attr, POINTER_HEADER + Attr->WidthInBytes * Attr->Height,
                              NULL, 0, &Returned);
}

static BOOL
IntPointerPosition(LONG x, LONG y, POINTL Hotspot, PVIDEO_POINTER_POSITION Pos)
{
   if (x < -32768 + Hotspot.x || x > 32767 + Hotspot.x ||
       y < -32768 + Hotspot.y || y > 32767 + Hotspot.y)
      return FALSE;

   Pos->Column = (SHORT)(x - Hotspot.x);
   Pos->Row = (SHORT)(y - Hotspot.y);
   return TRUE;
}

static BOOL
IntPointerImage(PVIDEO_POINTER_ATTRIBUTES Attr, SURFOBJ *Mask, SURFOBJ *Color,
                XLATEOBJ *Xlate, FLONG Flags)
{
   LONG Width, Height, x, y;
   PULONG Dest = (PULONG)Attr->Pixels;

   if (Color)
   {
      if (!Color->pvScan0 || Color->iBitmapFormat != BMF_32BPP ||
          (Xlate && !(Xlate->flXlate & XO_TRIVIAL)))
         return FALSE;
      Width = Color->sizlBitmap.cx;
      Height = Color->sizlBitmap.cy;
   }
   else
   {
      if (!Mask || (Flags & SPS_ALPHA) || (Mask->sizlBitmap.cy & 1))
         return FALSE;
      Width = Mask->sizlBitmap.cx;
      Height = Mask->sizlBitmap.cy / 2;
   }
   if (Width <= 0 || Width > POINTER_SIZE || Height <= 0 || Height > POINTER_SIZE)
      return FALSE;

   if (Flags & SPS_ALPHA)
   {
      for (y = 0; y < Height; ++y)
         RtlCopyMemory(Dest + y * Width, (PBYTE)Color->pvScan0 + y * Color->lDelta, Width * 4);
   }
   else
   {
      if (!Mask || !Mask->pvScan0 || Mask->iBitmapFormat != BMF_1BPP ||
          Mask->sizlBitmap.cx != Width || Mask->sizlBitmap.cy < Height)
         return FALSE;

      for (y = 0; y < Height; ++y)
      {
         PBYTE And = (PBYTE)Mask->pvScan0 + y * Mask->lDelta;
         PBYTE Xor = Color ? NULL : And + Height * Mask->lDelta;
         PULONG Pixels = Color ? (PULONG)((PBYTE)Color->pvScan0 + y * Color->lDelta) : NULL;
         for (x = 0; x < Width; ++x)
         {
            BYTE Bit = 0x80 >> (x & 7);
            ULONG Rgb = Pixels ? Pixels[x] & 0xffffff : (Xor[x >> 3] & Bit ? 0xffffff : 0);

            if (And[x >> 3] & Bit)
            {
               /* XOR with the underlying screen cannot be represented by alpha. */
               if (Rgb)
                  return FALSE;
               *Dest++ = 0;
            }
            else
               *Dest++ = 0xff000000 | Rgb;
         }
      }
   }

   Attr->Flags = VIDEO_MODE_COLOR_POINTER;
   Attr->Width = Width;
   Attr->Height = Height;
   Attr->WidthInBytes = Width * 4;
   return TRUE;
}

static VOID
IntUpdatePointer(PPDEV ppdev, const RECTL *NewRect, RECTL *prcl)
{
   const RECTL *Old = &ppdev->PointerRect;

   /* EngMovePointer has already restored and redrawn the shadow. Combine
    * overlapping positions without copying the gap on a long movement. */
   if (Old->left < NewRect->right && Old->right > NewRect->left &&
       Old->top < NewRect->bottom && Old->bottom > NewRect->top)
   {
      RECTL Dirty = {min(Old->left, NewRect->left), min(Old->top, NewRect->top),
                     max(Old->right, NewRect->right), max(Old->bottom, NewRect->bottom)};
      IntFlushRect(ppdev, &Dirty, NULL);
   }
   else
   {
      IntFlushRect(ppdev, Old, NULL);
      IntFlushRect(ppdev, NewRect, NULL);
   }
   ppdev->PointerRect = *NewRect;
   if (prcl)
      *prcl = *NewRect;
}


/*
 * DrvSetPointerShape
 *
 * Sets the new pointer shape.
 *
 * Status
 *    @implemented
 */

ULONG APIENTRY
DrvSetPointerShape(
   IN SURFOBJ *pso,
   IN SURFOBJ *psoMask,
   IN SURFOBJ *psoColor,
   IN XLATEOBJ *pxlo,
   IN LONG xHot,
   IN LONG yHot,
   IN LONG x,
   IN LONG y,
   IN RECTL *prcl,
   IN FLONG fl)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   RECTL Rect = {-1, -1, -1, -1};
   ULONG Result;
   PVIDEO_POINTER_ATTRIBUTES Attr = ppdev->Pointer;

   if (Attr)
   {
      VIDEO_POINTER_POSITION Pos;
      POINTL Hotspot = {xHot, yHot};

      if (IntPointerImage(Attr, psoMask, psoColor, pxlo, fl) &&
          xHot >= 0 && xHot < (LONG)Attr->Width &&
          yHot >= 0 && yHot < (LONG)Attr->Height &&
          IntPointerPosition(x, y, Hotspot, &Pos))
      {
         Attr->Column = Pos.Column;
         Attr->Row = Pos.Row;
         Attr->Enable = x != -1;
         if (IntRestorePointer(ppdev))
         {
            ppdev->PointerHotSpot = Hotspot;
            if (prcl)
               prcl->left = prcl->top = prcl->right = prcl->bottom = -1;
            return SPS_ACCEPT_NOEXCLUDE;
         }
      }

      EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_DISABLE_POINTER,
                         NULL, 0, NULL, 0, &Result);
      Attr->Width = Attr->Enable = 0;
      return SPS_DECLINE;
   }

   if (!ppdev->pShadowSurf)
      return EngSetPointerShape(pso, psoMask, psoColor, pxlo, xHot, yHot, x, y, prcl, fl);

   Result = EngSetPointerShape(ppdev->pShadowSurf, psoMask, psoColor, pxlo,
                               xHot, yHot, x, y, &Rect, fl);
   if (Result == SPS_ACCEPT_NOEXCLUDE)
      IntUpdatePointer(ppdev, &Rect, prcl);
   return Result;
}

/*
 * DrvMovePointer
 *
 * Moves the pointer to a new position and ensures that GDI does not interfere
 * with the display of the pointer.
 *
 * Status
 *    @implemented
 */

VOID APIENTRY
DrvMovePointer(
   IN SURFOBJ *pso,
   IN LONG x,
   IN LONG y,
   IN RECTL *prcl)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   RECTL Rect;
   PVIDEO_POINTER_ATTRIBUTES Attr = ppdev->Pointer;

   if (Attr)
   {
      VIDEO_POINTER_POSITION Pos;
      ULONG Returned;

      if (!Attr->Width)
         return;
      if (prcl)
         prcl->left = prcl->top = prcl->right = prcl->bottom = -1;
      if (x == -1 || !IntPointerPosition(x, y, ppdev->PointerHotSpot, &Pos) ||
          EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_POINTER_POSITION,
                             &Pos, sizeof(Pos), NULL, 0, &Returned))
      {
         EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_DISABLE_POINTER,
                            NULL, 0, NULL, 0, &Returned);
         Attr->Enable = FALSE;
         return;
      }

      Attr->Column = Pos.Column;
      Attr->Row = Pos.Row;
      if (!Attr->Enable)
         Attr->Enable = !EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_ENABLE_POINTER,
                                            NULL, 0, NULL, 0, &Returned);
      return;
   }

   if (!ppdev->pShadowSurf)
   {
      EngMovePointer(pso, x, y, prcl);
      return;
   }

   EngMovePointer(ppdev->pShadowSurf, x, y, &Rect);
   IntUpdatePointer(ppdev, &Rect, prcl);
}
