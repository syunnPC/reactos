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

#define FRAMEBUF_HOOKS (HOOK_BITBLT | HOOK_COPYBITS | HOOK_LINETO | HOOK_PAINT | \
                        HOOK_STRETCHBLTROP | HOOK_ALPHABLEND | HOOK_TRANSPARENTBLT | \
                        HOOK_GRADIENTFILL)

VOID
IntFlushRect(PPDEV ppdev, const RECTL *prcl, const CLIPOBJ *pco)
{
   SURFOBJ *pso = ppdev->pShadowSurf;
   LONG x1, x2, y1, y2, y;
   SIZE_T Offset, Length;
   ULONG PixelSize = ppdev->BitsPerPixel / 8;

   x1 = max(0, min(prcl->left, prcl->right));
   y1 = max(0, min(prcl->top, prcl->bottom));
   x2 = min((LONG)ppdev->ScreenWidth, max(prcl->left, prcl->right));
   y2 = min((LONG)ppdev->ScreenHeight, max(prcl->top, prcl->bottom));

   /* A trivial clip object need not have initialized bounds. */
   if (pco && pco->iDComplexity != DC_TRIVIAL)
   {
      x1 = max(x1, pco->rclBounds.left);
      y1 = max(y1, pco->rclBounds.top);
      x2 = min(x2, pco->rclBounds.right);
      y2 = min(y2, pco->rclBounds.bottom);
   }

   if (x1 >= x2 || y1 >= y2)
      return;

   Offset = x1 * PixelSize;
   Length = (x2 - x1) * PixelSize;
   for (y = y1; y < y2; y++)
   {
      RtlCopyMemory((PBYTE)ppdev->ScreenPtr + (SIZE_T)y * ppdev->ScreenDelta + Offset,
                    (PBYTE)pso->pvScan0 + (SIZE_T)y * pso->lDelta + Offset,
                    Length);
   }
}

static VOID
IntFlushScreen(PPDEV ppdev)
{
   RECTL Screen = {0, 0, ppdev->ScreenWidth, ppdev->ScreenHeight};

   if (ppdev->pShadowSurf)
      IntFlushRect(ppdev, &Screen, NULL);
}

/* BitBlt and CopyBits can be dispatched through the source surface. */
static SURFOBJ *
IntGetBitmap(SURFOBJ *pso)
{
   if (pso && pso->iType == STYPE_DEVICE && pso->dhpdev &&
       pso->dhsurf == (DHSURF)pso->dhpdev)
      return ((PPDEV)pso->dhpdev)->pShadowSurf;

   return pso;
}

BOOL APIENTRY
DrvBitBlt(SURFOBJ *psoDest, SURFOBJ *psoSrc, SURFOBJ *psoMask, CLIPOBJ *pco,
          XLATEOBJ *pxlo, RECTL *prclDest, POINTL *pptlSrc, POINTL *pptlMask,
          BRUSHOBJ *pbo, POINTL *pptlBrush, ROP4 rop4)
{
   SURFOBJ *pso = IntGetBitmap(psoDest);
   BOOL Result = EngBitBlt(pso, IntGetBitmap(psoSrc), IntGetBitmap(psoMask),
                           pco, pxlo, prclDest, pptlSrc, pptlMask, pbo, pptlBrush, rop4);
   if (pso != psoDest)
      IntFlushRect((PPDEV)psoDest->dhpdev, prclDest, pco);
   return Result;
}

BOOL APIENTRY
DrvCopyBits(SURFOBJ *psoDest, SURFOBJ *psoSrc, CLIPOBJ *pco, XLATEOBJ *pxlo,
            RECTL *prclDest, POINTL *pptlSrc)
{
   SURFOBJ *pso = IntGetBitmap(psoDest);
   BOOL Result = EngCopyBits(pso, IntGetBitmap(psoSrc), pco, pxlo, prclDest, pptlSrc);
   if (pso != psoDest)
      IntFlushRect((PPDEV)psoDest->dhpdev, prclDest, pco);
   return Result;
}

BOOL APIENTRY
DrvLineTo(SURFOBJ *pso, CLIPOBJ *pco, BRUSHOBJ *pbo, LONG x1, LONG y1,
          LONG x2, LONG y2, RECTL *prclBounds, MIX mix)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   RECTL Dirty = *prclBounds;
   BOOL Result = EngLineTo(ppdev->pShadowSurf, pco, pbo, x1, y1, x2, y2, prclBounds, mix);

   /* Include the starting pixel of a descending line. */
   if (x1 == Dirty.right && x1 < MAXLONG)
      Dirty.right++;
   if (y1 == Dirty.bottom && y1 < MAXLONG)
      Dirty.bottom++;
   IntFlushRect(ppdev, &Dirty, pco);
   return Result;
}

BOOL APIENTRY
DrvPaint(SURFOBJ *pso, CLIPOBJ *pco, BRUSHOBJ *pbo, POINTL *pptlBrush, MIX mix)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   BOOL Result = EngPaint(ppdev->pShadowSurf, pco, pbo, pptlBrush, mix);
   IntFlushRect(ppdev, &pco->rclBounds, pco);
   return Result;
}

BOOL APIENTRY
DrvStretchBltROP(SURFOBJ *psoDest, SURFOBJ *psoSrc, SURFOBJ *psoMask, CLIPOBJ *pco,
                 XLATEOBJ *pxlo, COLORADJUSTMENT *pca, POINTL *pptlOrigin,
                 RECTL *prclDest, RECTL *prclSrc, POINTL *pptlMask, ULONG Mode,
                 BRUSHOBJ *pbo, DWORD rop4)
{
   PPDEV ppdev = (PPDEV)psoDest->dhpdev;
   RECTL Dest = *prclDest;
   BOOL Result = EngStretchBltROP(ppdev->pShadowSurf, IntGetBitmap(psoSrc),
                                  IntGetBitmap(psoMask), pco, pxlo, pca, pptlOrigin,
                                  &Dest, prclSrc, pptlMask, Mode, pbo, rop4);
   IntFlushRect(ppdev, prclDest, pco);
   return Result;
}

BOOL APIENTRY
DrvAlphaBlend(SURFOBJ *psoDest, SURFOBJ *psoSrc, CLIPOBJ *pco, XLATEOBJ *pxlo,
              RECTL *prclDest, RECTL *prclSrc, BLENDOBJ *pBlend)
{
   PPDEV ppdev = (PPDEV)psoDest->dhpdev;
   BOOL Result = EngAlphaBlend(ppdev->pShadowSurf, IntGetBitmap(psoSrc), pco,
                               pxlo, prclDest, prclSrc, pBlend);
   IntFlushRect(ppdev, prclDest, pco);
   return Result;
}

BOOL APIENTRY
DrvTransparentBlt(SURFOBJ *psoDest, SURFOBJ *psoSrc, CLIPOBJ *pco, XLATEOBJ *pxlo,
                  RECTL *prclDest, RECTL *prclSrc, ULONG Color, ULONG Reserved)
{
   PPDEV ppdev = (PPDEV)psoDest->dhpdev;
   BOOL Result = EngTransparentBlt(ppdev->pShadowSurf, IntGetBitmap(psoSrc), pco,
                                   pxlo, prclDest, prclSrc, Color, Reserved);
   IntFlushRect(ppdev, prclDest, pco);
   return Result;
}

BOOL APIENTRY
DrvGradientFill(SURFOBJ *pso, CLIPOBJ *pco, XLATEOBJ *pxlo, TRIVERTEX *pVertex,
                ULONG nVertex, PVOID pMesh, ULONG nMesh, RECTL *prclExtents,
                POINTL *pptlOrigin, ULONG Mode)
{
   PPDEV ppdev = (PPDEV)pso->dhpdev;
   BOOL Result = EngGradientFill(ppdev->pShadowSurf, pco, pxlo, pVertex, nVertex,
                                 pMesh, nMesh, prclExtents, pptlOrigin, Mode);
   IntFlushRect(ppdev, prclExtents, pco);
   return Result;
}

static VOID
IntDeleteShadow(PPDEV ppdev)
{
   if (ppdev->pShadowSurf)
   {
      EngUnlockSurface(ppdev->pShadowSurf);
      ppdev->pShadowSurf = NULL;
   }
   if (ppdev->hShadowSurf)
   {
      EngDeleteSurface(ppdev->hShadowSurf);
      ppdev->hShadowSurf = NULL;
   }
}

static HSURF
IntCreateShadow(PPDEV ppdev, SIZEL Size, ULONG Format)
{
   HSURF hSurface;

   ppdev->hShadowSurf = (HSURF)EngCreateBitmap(Size, 0, Format, BMF_TOPDOWN, NULL);
   if (!ppdev->hShadowSurf)
      return NULL;

   if (EngAssociateSurface(ppdev->hShadowSurf, ppdev->hDevEng, 0))
   {
      ppdev->pShadowSurf = EngLockSurface(ppdev->hShadowSurf);
      if (ppdev->pShadowSurf)
      {
         hSurface = EngCreateDeviceSurface((DHSURF)ppdev, Size, Format);
         if (hSurface)
         {
            if (EngAssociateSurface(hSurface, ppdev->hDevEng, FRAMEBUF_HOOKS))
               return hSurface;
            EngDeleteSurface(hSurface);
         }
      }
   }

   IntDeleteShadow(ppdev);
   return NULL;
}

HSURF APIENTRY
DrvEnableSurface(
   IN DHPDEV dhpdev)
{
   PPDEV ppdev = (PPDEV)dhpdev;
   HSURF hSurface;
   ULONG BitmapType;
   SIZEL ScreenSize;
   VIDEO_MEMORY VideoMemory;
   VIDEO_MEMORY_INFORMATION VideoMemoryInfo;
   ULONG ulTemp;
   ULONG RowBytes;

   /*
    * Set video mode of our adapter.
    */

   if (EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_CURRENT_MODE,
                          &(ppdev->ModeIndex), sizeof(ULONG), NULL, 0,
                          &ulTemp))
   {
      return NULL;
   }

   /*
    * Map the framebuffer into our memory.
    */

   VideoMemory.RequestedVirtualAddress = NULL;
   if (EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_MAP_VIDEO_MEMORY,
                          &VideoMemory, sizeof(VIDEO_MEMORY),
                          &VideoMemoryInfo, sizeof(VIDEO_MEMORY_INFORMATION),
                          &ulTemp))
   {
      return NULL;
   }

   ppdev->ScreenPtr = VideoMemoryInfo.FrameBufferBase;

   switch (ppdev->BitsPerPixel)
   {
      case 8:
         IntSetPalette(dhpdev, ppdev->PaletteEntries, 0, 256);
         BitmapType = BMF_8BPP;
         break;

      case 16:
         BitmapType = BMF_16BPP;
         break;

      case 24:
         BitmapType = BMF_24BPP;
         break;

      case 32:
         BitmapType = BMF_32BPP;
         break;

      default:
         goto Failure;
   }

   ppdev->iDitherFormat = BitmapType;

   ScreenSize.cx = ppdev->ScreenWidth;
   ScreenSize.cy = ppdev->ScreenHeight;

   if (ScreenSize.cx <= 0 || ScreenSize.cy <= 0 ||
       !ppdev->ScreenDelta || ppdev->ScreenDelta > (MAXDWORD - 31) / 8 ||
       ppdev->ScreenWidth > ppdev->ScreenDelta / (ppdev->BitsPerPixel / 8) ||
       ppdev->ScreenHeight > MAXDWORD / ppdev->ScreenDelta)
   {
      goto Failure;
   }

   RowBytes = ppdev->ScreenWidth * (ppdev->BitsPerPixel / 8);
   if (!ppdev->ScreenPtr || ppdev->ScreenHeight > MAXDWORD / ((RowBytes + 3) & ~3UL) ||
       (ppdev->ScreenHeight - 1) * ppdev->ScreenDelta + RowBytes > VideoMemoryInfo.FrameBufferLength)
   {
      goto Failure;
   }

   hSurface = IntCreateShadow(ppdev, ScreenSize, BitmapType);
   if (hSurface)
   {
      IntFlushScreen(ppdev);
   }
   else
   {
      hSurface = (HSURF)EngCreateBitmap(ScreenSize, ppdev->ScreenDelta, BitmapType,
                                        BMF_TOPDOWN, ppdev->ScreenPtr);
      if (!hSurface)
         goto Failure;

      if (!EngAssociateSurface(hSurface, ppdev->hDevEng, 0))
      {
         EngDeleteSurface(hSurface);
         goto Failure;
      }
   }

   ppdev->hSurfEng = hSurface;
   return hSurface;

Failure:
   DrvDisableSurface(dhpdev);
   return NULL;
}

/*
 * DrvDisableSurface
 *
 * Used by GDI to notify a driver that the surface created by DrvEnableSurface
 * for the current device is no longer needed.
 *
 * Status
 *    @implemented
 */

VOID APIENTRY
DrvDisableSurface(
   IN DHPDEV dhpdev)
{
   DWORD ulTemp;
   VIDEO_MEMORY VideoMemory;
   PPDEV ppdev = (PPDEV)dhpdev;

   if (ppdev->hSurfEng)
   {
      EngDeleteSurface(ppdev->hSurfEng);
      ppdev->hSurfEng = NULL;
   }
   IntDeleteShadow(ppdev);
   RtlZeroMemory(&ppdev->PointerRect, sizeof(ppdev->PointerRect));

#ifdef EXPERIMENTAL_MOUSE_CURSOR_SUPPORT
   /* Clear all mouse pointer surfaces. */
   DrvSetPointerShape(NULL, NULL, NULL, NULL, 0, 0, 0, 0, NULL, 0);
#endif

   /*
    * Unmap the framebuffer.
    */

   if (!ppdev->ScreenPtr)
      return;

   VideoMemory.RequestedVirtualAddress = ppdev->ScreenPtr;
   ppdev->ScreenPtr = NULL;
   EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                      &VideoMemory, sizeof(VIDEO_MEMORY), NULL, 0, &ulTemp);
}

/*
 * DrvAssertMode
 *
 * Sets the mode of the specified physical device to either the mode specified
 * when the PDEV was initialized or to the default mode of the hardware.
 *
 * Status
 *    @implemented
 */

BOOL APIENTRY
DrvAssertMode(
   IN DHPDEV dhpdev,
   IN BOOL bEnable)
{
   PPDEV ppdev = (PPDEV)dhpdev;
   ULONG ulTemp;

   if (bEnable)
   {
      /*
       * Reinitialize the device to a clean state.
       */
      if (EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_CURRENT_MODE,
                             &(ppdev->ModeIndex), sizeof(ULONG), NULL, 0,
                             &ulTemp))
      {
          /* We failed, bail out */
          return FALSE;
      }
      if (ppdev->BitsPerPixel == 8)
      {
         IntSetPalette(dhpdev, ppdev->PaletteEntries, 0, 256);
      }

      IntFlushScreen(ppdev);
      return TRUE;
   }
   else
   {
      /*
       * Call the miniport driver to reset the device to a known state.
       */
      return !EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_RESET_DEVICE,
                                 NULL, 0, NULL, 0, &ulTemp);
   }
}
