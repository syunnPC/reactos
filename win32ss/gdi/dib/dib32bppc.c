/*
 * PROJECT:         Win32 subsystem
 * LICENSE:         See COPYING in the top level directory
 * FILE:            win32ss/gdi/dib/dib32bppc.c
 * PURPOSE:         C language equivalents of asm optimised 32bpp functions
 * PROGRAMMERS:     Jason Filby
 *                  Magnus Olsen
 */

#include <win32k.h>
#ifdef _M_AMD64
#include <intrin.h>
#endif

#define NDEBUG
#include <debug.h>

VOID
DIB_32BPP_HLine(SURFOBJ *SurfObj, LONG x1, LONG x2, LONG y, ULONG c)
{
  PULONG Row = (PULONG)((PBYTE)SurfObj->pvScan0 + y * SurfObj->lDelta) + x1;

  if (x2 <= x1)
    return;
#ifdef _M_AMD64
  __stosd(Row, c, x2 - x1);
#else
  while (x1++ < x2)
    *Row++ = c;
#endif
}

BOOLEAN
DIB_32BPP_ColorFill(SURFOBJ* DestSurface, RECTL* DestRect, ULONG color)
{
  LONG DestY;

  RECTL_vMakeWellOrdered(DestRect);
  for (DestY = DestRect->top; DestY < DestRect->bottom; ++DestY)
    DIB_32BPP_HLine(DestSurface, DestRect->left, DestRect->right, DestY, color);

  return TRUE;
}
