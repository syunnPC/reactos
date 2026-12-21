/*
 * PROJECT:         ReactOS Win32k subsystem
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            win32ss/user/ntuser/windc.c
 * PURPOSE:         Window DC management
 * COPYRIGHT:       Copyright 2007 ReactOS Team
 */

#include <win32k.h>
#include "../../../base/system/dwm/channel.h"
DBG_DEFAULT_CHANNEL(UserDce);

/* GLOBALS *******************************************************************/

/* NOTE: I think we should store this per window station (including GDI objects) */
/* Answer: No, use the DCE pMonitor to compare with! */

#define LEDce (UserSession()->DceList)
#define DCECount (UserSession()->DceCount)

#define DCX_CACHECOMPAREMASK (DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN | \
                              DCX_NORESETATTRS | DCX_LOCKWINDOWUPDATE | \
                              DCX_LAYEREDWIN | DCX_CACHE | DCX_WINDOW | \
                              DCX_PARENTCLIP)

/* USER serializes desktop membership and surface lifetime. GDI drawing can
 * run without USER, so only touch the damage accumulator under DwmLock. */
typedef struct _DWM_DESKTOP
{
    LIST_ENTRY Link, Surfaces;
    PWND Desktop;
    PTHREADINFO Owner;
    HWND Server;
    PKEVENT Event;
    BOOL Ready;
} DWM_DESKTOP;

typedef struct _DWM_SURFACE
{
    LIST_ENTRY Link;
    DWM_DESKTOP *Manager;
    PSURFACE Bitmap;
    PENGSECTION Section;
    DWM_SURFACE_INFO Info;
    RECT Pending;
    ULONG Writers;
    BOOL InScene;
} DWM_SURFACE;

static LIST_ENTRY DwmDesktops;
static FAST_MUTEX DwmLock;
LPSTR NTAPI PsGetProcessImageFileName(PEPROCESS Process);

static DWM_DESKTOP *
DwmFind(PWND Desktop)
{
    PLIST_ENTRY Entry;
    for (Entry = DwmDesktops.Flink; Entry != &DwmDesktops; Entry = Entry->Flink)
    {
        DWM_DESKTOP *Manager = CONTAINING_RECORD(Entry, DWM_DESKTOP, Link);
        if (Manager->Desktop == Desktop)
            return Manager;
    }
    return NULL;
}

static PWND
DwmRoot(PWND Window)
{
    while (Window && Window->spwndParent && !UserIsDesktopWindow(Window->spwndParent))
        Window = Window->spwndParent;
    return Window;
}

static DWM_DESKTOP *
DwmManager(PWND Root)
{
    return Root ? DwmFind(UserIsDesktopWindow(Root) ? Root : Root->spwndParent) : NULL;
}

BOOL FASTCALL
DwmRedirected(PWND Window)
{
    return !IsListEmpty(&DwmDesktops) && DwmManager(DwmRoot(Window)) != NULL;
}

static VOID
DwmReleaseBitmap(DWM_SURFACE *Surface)
{
    if (!Surface->Bitmap)
        return;

    ExAcquireFastMutex(&DwmLock);
    Surface->Bitmap->hMirrorParent = NULL;
    ExReleaseFastMutex(&DwmLock);
    /* BMF_KMSECTION keeps the kernel view alive until the last DC drops it.
     * The compositor retires its own read-only view after the next snapshot. */
    SURFACE_ShareUnlockSurface(Surface->Bitmap);
    EngFreeSectionMem(Surface->Section, NULL);
    Surface->Bitmap = NULL;
    Surface->Info.Bits = NULL;
}

static VOID
DwmFreeSurface(DWM_SURFACE *Surface)
{
    RemoveEntryList(&Surface->Link);
    DwmReleaseBitmap(Surface);
    ExFreePoolWithTag(Surface, USERTAG_REDIRECT);
}

static DWM_SURFACE *
DwmLookup(DWM_DESKTOP *Manager, PWND Root)
{
    PLIST_ENTRY Entry;
    for (Entry = Manager->Surfaces.Flink; Entry != &Manager->Surfaces; Entry = Entry->Flink)
    {
        DWM_SURFACE *Surface = CONTAINING_RECORD(Entry, DWM_SURFACE, Link);
        if (Surface->Info.Window == UserHMGetHandle(Root))
            return Surface;
    }
    return NULL;
}

static DWM_SURFACE *
DwmEnsure(DWM_DESKTOP *Manager, PWND Root)
{
    DWM_SURFACE *Surface = DwmLookup(Manager, Root);
    ULONG Width = (ULONG)Root->rcWindow.right - Root->rcWindow.left;
    ULONG Height = (ULONG)Root->rcWindow.bottom - Root->rcWindow.top;
    PSURFACE Bitmap;
    PVOID Section, Bits;
    ULONG Row, Bytes;

    if (!Width || !Height || Width > 16384 || Height > 16384 || Width * Height > 16777216)
        return NULL;

    if (Surface && Surface->Bitmap &&
        Surface->Bitmap->SurfObj.sizlBitmap.cx == Width &&
        Surface->Bitmap->SurfObj.sizlBitmap.cy == Height)
        return Surface;

    if (!Surface)
    {
        Surface = ExAllocatePoolWithTag(PagedPool, sizeof(*Surface), USERTAG_REDIRECT);
        if (!Surface)
            return NULL;
        RtlZeroMemory(Surface, sizeof(*Surface));
        Surface->Info.Window = UserHMGetHandle(Root);
        Surface->Info.Alpha = 255;
        if (Root->ExStyle & WS_EX_LAYERED)
            DwmReadLayer(Root, &Surface->Info);
        Surface->Manager = Manager;
        InsertTailList(&Manager->Surfaces, &Surface->Link);
    }

    Bytes = Width * Height * sizeof(DWORD);
    Bits = EngAllocSectionMem(&Section, FL_ZERO_MEMORY, Bytes, USERTAG_REDIRECT);
    if (!Bits)
        return NULL;
    Bitmap = SURFACE_AllocSurface(STYPE_BITMAP, Width, Height, BMF_32BPP,
                                  BMF_TOPDOWN | BMF_KMSECTION, Width * 4, Bytes, Bits);
    if (!Bitmap)
    {
        EngFreeSectionMem(Section, Bits);
        return NULL;
    }
    /* The bitmap is internal. Only DC references and the window own it. */
    GDIOBJ_vSetObjectOwner(&Bitmap->BaseObject, GDI_OBJ_HMGR_PUBLIC);
    SURFACE_ShareLockByPointer(Bitmap);
    GDIOBJ_vDeleteObject(&Bitmap->BaseObject);
    if (Surface->Bitmap)
    {
        SURFOBJ *Old = &Surface->Bitmap->SurfObj;
        for (Row = 0; Row < min(Height, (ULONG)Old->sizlBitmap.cy); ++Row)
            RtlCopyMemory((PBYTE)Bits + Row * Width * 4,
                          (PBYTE)Old->pvBits + Row * Old->lDelta,
                          min(Width, (ULONG)Old->sizlBitmap.cx) * 4);
        DwmReleaseBitmap(Surface);
    }
    Surface->Bitmap = Bitmap;
    Surface->Section = Section;
    Bitmap->hMirrorParent = Surface;
    Surface->Writers = 0;
    RECTL_vSetEmptyRect(&Surface->Pending);
    RECTL_vSetRect(&Surface->Info.Dirty, 0, 0, Width, Height);
    KeSetEvent(Manager->Event, IO_NO_INCREMENT, FALSE);
    return Surface;
}

VOID FASTCALL
DwmBeginDraw(PDC Dc, const RECT *Rect)
{
    DWM_SURFACE *Surface;
    RECT Dirty = Dc->erclClip;
    /* Text output may prepare the DC before its ink bounds are known. */
    if (Rect && Rect->left != Rect->right && Rect->top != Rect->bottom)
    {
        Dirty = *Rect;
        RECTL_vMakeWellOrdered(&Dirty);
        RECTL_bIntersectRect(&Dirty, &Dirty, &Dc->erclClip);
    }

    ExAcquireFastMutex(&DwmLock);
    Surface = Dc->dclevel.pSurface->hMirrorParent;
    if (Surface)
    {
        ++Surface->Writers;
        RECTL_bUnionRect(&Surface->Pending, &Surface->Pending, &Dirty);
    }
    ExReleaseFastMutex(&DwmLock);
}

VOID FASTCALL
DwmEndDraw(PDC Dc)
{
    DWM_SURFACE *Surface;
    ExAcquireFastMutex(&DwmLock);
    Surface = Dc->dclevel.pSurface->hMirrorParent;
    if (Surface && Surface->Writers && !--Surface->Writers &&
        !RECTL_bIsEmptyRect(&Surface->Pending))
    {
        RECTL_bUnionRect(&Surface->Info.Dirty, &Surface->Info.Dirty, &Surface->Pending);
        RECTL_vSetEmptyRect(&Surface->Pending);
        KeSetEvent(Surface->Manager->Event, IO_NO_INCREMENT, FALSE);
    }
    ExReleaseFastMutex(&DwmLock);
}

VOID FASTCALL
DwmLayerChanged(PWND Window, DWORD Flags, BYTE Alpha, COLORREF Key, BOOL PerPixel)
{
    DWM_DESKTOP *Manager = DwmManager(Window);
    DWM_SURFACE *Surface;
    if (!Manager || !(Surface = DwmEnsure(Manager, Window)))
        return;
    Surface->Info.LayerFlags = Flags;
    Surface->Info.Alpha = (Flags & LWA_ALPHA) ? Alpha : 255;
    Surface->Info.Key = Key;
    Surface->Info.PerPixel = PerPixel;
    KeSetEvent(Manager->Event, IO_NO_INCREMENT, FALSE);
}

static VOID
DwmBind(HDC Handle, PWND Window, ULONG Flags, PREGION Visible)
{
    PWND Root = DwmRoot(Window);
    DWM_DESKTOP *Manager = DwmManager(Root);
    DWM_SURFACE *Surface = Manager && ((Flags & DCX_LAYEREDWIN) ||
                           (Root->style & (WS_VISIBLE | WS_MINIMIZE)) == WS_VISIBLE)
                         ? DwmEnsure(Manager, Root) : NULL;
    RECT Rect = {0};
    PDC Dc;

    /* VIS leaves redirected windows unclipped by the desktop. In particular,
     * minimized windows can have coordinates far outside the display. Never
     * pass those coordinates to a screen DC when no backing store exists. */
    if (Manager && Visible)
    {
        if (Surface)
            REGION_CropRegion(Visible, Visible, &Root->rcWindow);
        else
            REGION_SetRectRgn(Visible, 0, 0, 0, 0);
    }
    Dc = DC_LockDc(Handle);
    if (!Dc)
        return;
    if (Window)
        Rect = (Flags & DCX_WINDOW) ? Window->rcWindow : Window->rcClient;
    if (Surface)
    {
        LONG X = Root->rcWindow.left, Y = Root->rcWindow.top;
        if (Visible)
            REGION_bOffsetRgn(Visible, -X, -Y);
        RECTL_vOffsetRect(&Rect, -X, -Y);
        if (Dc->dclevel.pSurface != Surface->Bitmap)
            DC_vSelectSurface(Dc, Surface->Bitmap);
        Dc->fs |= DC_REDIRECTION;
    }
    else if (Dc->fs & DC_REDIRECTION)
    {
        DC_vSelectSurface(Dc, Dc->ppdev->pSurface);
        Dc->fs &= ~DC_REDIRECTION;
    }
    else
    {
        DC_UnlockDc(Dc);
        return;
    }
    Dc->ptlDCOrig.x = Rect.left;
    Dc->ptlDCOrig.y = Rect.top;
    DC_vSetBrushOrigin(Dc, Dc->dclevel.ptlBrushOrigin.x, Dc->dclevel.ptlBrushOrigin.y);
    DC_UnlockDc(Dc);
}

static VOID
DwmRedraw(PWND Desktop)
{
    PREGION Region = IntSysCreateRectpRgnIndirect(&Desktop->rcWindow);
    DceResetActiveDCEs(Desktop);
    if (Region)
    {
        IntInvalidateWindows(Desktop, Region,
                             RDW_FRAME | RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        REGION_Delete(Region);
    }
}

static VOID
DwmNotify(PWND Desktop)
{
    PWND Child;
    for (Child = Desktop->spwndChild; Child; Child = Child->spwndNext)
        UserPostMessage(UserHMGetHandle(Child), 0x031e /* WM_DWMCOMPOSITIONCHANGED */, 0, 0);
}

static VOID
DwmDetach(DWM_DESKTOP *Manager)
{
    PWND Desktop = Manager->Desktop;
    RemoveEntryList(&Manager->Link);
    DwmRedraw(Desktop);
    if (Manager->Ready)
        DwmNotify(Desktop);
    while (!IsListEmpty(&Manager->Surfaces))
        DwmFreeSurface(CONTAINING_RECORD(Manager->Surfaces.Flink, DWM_SURFACE, Link));
    ObDereferenceObject(Manager->Event);
    ExFreePoolWithTag(Manager, USERTAG_REDIRECT);
}

static ULONG
DwmSnapshot(DWM_DESKTOP *Manager, DWM_SCENE *Scene)
{
    PWND Window;
    PLIST_ENTRY Entry;
    ULONG Count = 0, Capacity;
    _SEH2_TRY
    {
        ProbeForRead(Scene, sizeof(ULONG), sizeof(ULONG));
        Capacity = Scene->Capacity;
        if (!Capacity || Capacity > 65536)
            _SEH2_YIELD(return 0;)
        ProbeForWrite(Scene->Windows, Capacity * sizeof(DWM_SURFACE_INFO), sizeof(ULONG));
        for (Window = Manager->Desktop->spwndChild; Window; Window = Window->spwndNext)
            if ((Window->style & (WS_VISIBLE | WS_MINIMIZE)) == WS_VISIBLE)
                ++Count;
        if (Count + 1 > Capacity)
            _SEH2_YIELD(return Count + 1;)
        for (Entry = Manager->Surfaces.Flink; Entry != &Manager->Surfaces; Entry = Entry->Flink)
            CONTAINING_RECORD(Entry, DWM_SURFACE, Link)->InScene = FALSE;
        Count = 0;
        for (Window = Manager->Desktop->spwndChild; ; Window = Window->spwndNext)
        {
            DWM_SURFACE *Surface;
            DWM_SURFACE_INFO Info;
            if (!Window)
                Window = Manager->Desktop;
            else if ((Window->style & (WS_VISIBLE | WS_MINIMIZE)) != WS_VISIBLE)
                continue;

            Surface = DwmEnsure(Manager, Window);
            if (!Surface && !RECTL_bIsEmptyRect(&Window->rcWindow))
                _SEH2_YIELD(return 0;)
            if (Surface && !Surface->Info.Bits)
            {
                PVOID Base = NULL;
                SIZE_T Size = 0;
                LARGE_INTEGER Offset = {0};
                if (!NT_SUCCESS(MmMapViewOfSection(Surface->Section->pvSectionObject,
                    PsGetCurrentProcess(), &Base, 0, 0, &Offset, &Size, ViewUnmap, SEC_NO_CHANGE, PAGE_READONLY)))
                    _SEH2_YIELD(return 0;)
                Surface->Info.Bits = Base;
            }
            if (Surface)
            {
                ExAcquireFastMutex(&DwmLock);
                Surface->InScene = TRUE;
                Info = Surface->Info;
                RECTL_vSetEmptyRect(&Surface->Info.Dirty);
                ExReleaseFastMutex(&DwmLock);
                Info.Bounds = Window->rcWindow;
                Info.Client = Window->rcClient;
                Info.Style = Window->style;
                Info.ExStyle = Window->ExStyle;
                Scene->Windows[Count++] = Info;
            }
            if (Window == Manager->Desktop)
                break;
        }
        /* The compositor unmaps views absent from this snapshot. A hidden
         * or zero-sized window must acquire a new view when it returns. */
        for (Entry = Manager->Surfaces.Flink; Entry != &Manager->Surfaces; Entry = Entry->Flink)
        {
            DWM_SURFACE *Surface = CONTAINING_RECORD(Entry, DWM_SURFACE, Link);
            if (!Surface->InScene)
                Surface->Info.Bits = NULL;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Count = 0;
    }
    _SEH2_END;
    return Count;
}

static HDC
DwmControl(PWND Window, HANDLE Argument, ULONG Operation)
{
    PTHREADINFO Thread = GetW32ThreadInfo();
    PWND Desktop = Thread->pDeskInfo ? Thread->pDeskInfo->spwnd : NULL;
    DWM_DESKTOP *Manager = DwmFind(Desktop);
    PKEVENT Event;

    if (Operation == DCX_DWM_QUERY)
        return Manager && Manager->Ready ? (HDC)Manager->Server : NULL;
    if (Operation == DCX_DWM_ATTACH)
    {
        if (!Desktop || Desktop != UserGetDesktopWindow() || Manager || !Window ||
            Window->head.pti != Thread || Window->spwndParent != Desktop ||
            _stricmp(PsGetProcessImageFileName(PsGetCurrentProcess()), "dwm.exe") ||
            !NT_SUCCESS(ObReferenceObjectByHandle(Argument, EVENT_MODIFY_STATE,
                        *ExEventObjectType, UserMode, (PVOID *)&Event, NULL)))
            return NULL;
        Manager = ExAllocatePoolWithTag(PagedPool, sizeof(*Manager), USERTAG_REDIRECT);
        if (!Manager)
        {
            ObDereferenceObject(Event);
            return NULL;
        }
        Manager->Desktop = Desktop;
        Manager->Owner = Thread;
        Manager->Server = UserHMGetHandle(Window);
        Manager->Ready = FALSE;
        Manager->Event = Event;
        InitializeListHead(&Manager->Surfaces);
        InsertTailList(&DwmDesktops, &Manager->Link);
        DwmRedraw(Desktop);
        KeSetEvent(Event, IO_NO_INCREMENT, FALSE);
        return (HDC)Manager->Server;
    }
    if (!Manager || Manager->Owner != Thread)
        return NULL;
    if (Operation == DCX_DWM_READY)
    {
        if (!Manager->Ready)
        {
            Manager->Ready = TRUE;
            DwmNotify(Desktop);
        }
        return (HDC)Manager->Server;
    }
    if (Operation == DCX_DWM_SNAPSHOT)
        return (HDC)(ULONG_PTR)DwmSnapshot(Manager, Argument);
    DwmDetach(Manager);
    return (HDC)(ULONG_PTR)1;
}

/* FUNCTIONS *****************************************************************/

CODE_SEG("INIT")
NTSTATUS
NTAPI
InitDCEImpl(VOID)
{
    InitializeListHead(&LEDce);
    InitializeListHead(&DwmDesktops);
    ExInitializeFastMutex(&DwmLock);
    return STATUS_SUCCESS;
}

//
// This should be moved to dc.c or dcutil.c.
//
HDC FASTCALL
DceCreateDisplayDC(VOID)
{
  UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"DISPLAY");

  if (!co_IntGraphicsCheck(TRUE))
  {
    if (UserSession()->Id)
      return NULL;
    KeBugCheckEx(VIDEO_DRIVER_INIT_FAILURE, 0, 0, 0, USER_VERSION);
  }

  return IntGdiCreateDC(&DriverName, NULL, NULL, NULL, FALSE);
}

/* Returns the DCE pointer from the HDC handle */
DCE*
FASTCALL
DceGetDceFromDC(HDC hdc)
{
    PLIST_ENTRY ListEntry;
    DCE* dce;

    ListEntry = LEDce.Flink;
    while (ListEntry != &LEDce)
    {
        dce = CONTAINING_RECORD(ListEntry, DCE, List);
        ListEntry = ListEntry->Flink;
        if (dce->hDC == hdc)
            return dce;
    }

    return NULL;
}

static
PREGION FASTCALL
DceGetVisRgn(PWND Window, ULONG Flags, HWND hWndChild, ULONG CFlags)
{
    PREGION Rgn;
    if ((Flags & DCX_LAYEREDWIN) && (Window->ExStyle & WS_EX_LAYERED) &&
       UserIsDesktopWindow(Window->spwndParent) && DwmRedirected(Window))
       return IntSysCreateRectpRgnIndirect(&Window->rcWindow);

   Rgn = VIS_ComputeVisibleRegion( Window,
                                    0 == (Flags & DCX_WINDOW),
                                    0 != (Flags & DCX_CLIPCHILDREN),
                                    0 != (Flags & DCX_CLIPSIBLINGS));
    /* Caller expects a non-null region */
    if (!Rgn)
        Rgn = IntSysCreateRectpRgn(0, 0, 0, 0);
    return Rgn;
}

PDCE FASTCALL
DceAllocDCE(PWND Window OPTIONAL, DCE_TYPE Type)
{
  PDCE pDce;

  pDce = ExAllocatePoolWithTag(PagedPool, sizeof(DCE), USERTAG_DCE);
  if(!pDce)
        return NULL;

  pDce->hDC = DceCreateDisplayDC();
  if (!pDce->hDC)
  {
      ExFreePoolWithTag(pDce, USERTAG_DCE);
      return NULL;
  }
  DCECount++;
  TRACE("Alloc DCE's! %d\n",DCECount);
  pDce->hwndCurrent = (Window ? UserHMGetHandle(Window) : NULL);
  pDce->pwndOrg  = Window;
  pDce->pwndClip = Window;
  pDce->hrgnClip = NULL;
  pDce->hrgnClipPublic = NULL;
  pDce->hrgnSavedVis = NULL;
  pDce->ppiOwner = NULL;

  InsertTailList(&LEDce, &pDce->List);

  DCU_SetDcUndeletable(pDce->hDC);

  if (Type == DCE_WINDOW_DC || Type == DCE_CLASS_DC) // Window DCE have ownership.
  {
     pDce->ptiOwner = GetW32ThreadInfo();
  }
  else
  {
     TRACE("FREE DCATTR!!!! NOT DCE_WINDOW_DC!!!!! hDC-> %p\n", pDce->hDC);
     GreSetDCOwner(pDce->hDC, GDI_OBJ_HMGR_NONE);
     pDce->ptiOwner = NULL;
  }

  if (Type == DCE_CACHE_DC)
  {
     pDce->DCXFlags = DCX_CACHE | DCX_DCEEMPTY;
  }
  else
  {
     pDce->DCXFlags = DCX_DCEBUSY;
     if (Window)
     {
        if (Type == DCE_WINDOW_DC)
        {
          if (Window->style & WS_CLIPCHILDREN) pDce->DCXFlags |= DCX_CLIPCHILDREN;
          if (Window->style & WS_CLIPSIBLINGS) pDce->DCXFlags |= DCX_CLIPSIBLINGS;
        }
     }
  }
  return(pDce);
}

static VOID APIENTRY
DceSetDrawable( PWND Window OPTIONAL,
                HDC hDC,
                ULONG Flags,
                BOOL SetClipOrigin)
{
  RECTL rect = {0,0,0,0};

  if (Window)
  {
      if (Flags & DCX_WINDOW)
      {
         rect = Window->rcWindow;
      }
      else
      {
         rect = Window->rcClient;
      }
  }

  /* Set DC Origin and Window Rectangle */
  GreSetDCOrg( hDC, rect.left, rect.top, &rect);
}


static VOID FASTCALL
DceDeleteClipRgn(DCE* Dce)
{
   Dce->DCXFlags &= ~(DCX_EXCLUDERGN | DCX_INTERSECTRGN);

   if (Dce->DCXFlags & DCX_KEEPCLIPRGN )
   {
      Dce->DCXFlags &= ~DCX_KEEPCLIPRGN;
   }
   else if (Dce->hrgnClip != NULL)
   {
      GreDeleteObject(Dce->hrgnClip);
   }

   Dce->hrgnClip = NULL;

   /* Make it dirty so that the vis rgn gets recomputed next time */
   Dce->DCXFlags |= DCX_DCEDIRTY;
   IntGdiSetHookFlags(Dce->hDC, DCHF_INVALIDATEVISRGN);
}

VOID
FASTCALL
DceUpdateVisRgn(DCE *Dce, PWND Window, ULONG Flags)
{
   PREGION RgnVisible = NULL;
   ULONG DcxFlags;
   PWND DesktopWindow;

   if (Flags & DCX_PARENTCLIP)
   {
      PWND Parent;

      Parent = Window->spwndParent;
      if (!Parent)
      {
         RgnVisible = NULL;
         goto noparent;
      }

      if (Parent->style & WS_CLIPSIBLINGS)
      {
         DcxFlags = DCX_CLIPSIBLINGS |
                    (Flags & ~(DCX_CLIPCHILDREN | DCX_WINDOW));
      }
      else
      {
         DcxFlags = Flags & ~(DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN | DCX_WINDOW);
      }
      RgnVisible = DceGetVisRgn(Parent, DcxFlags, UserHMGetHandle(Window), Flags);
   }
   else if (Window == NULL)
   {
      DesktopWindow = UserGetWindowObject(IntGetDesktopWindow());
      if (NULL != DesktopWindow)
      {
         RgnVisible = IntSysCreateRectpRgnIndirect(&DesktopWindow->rcWindow);
      }
      else
      {
         RgnVisible = NULL;
      }
   }
   else
   {
      RgnVisible = DceGetVisRgn(Window, Flags, 0, 0);
   }

noparent:
   if (Flags & DCX_INTERSECTRGN)
   {
      PREGION RgnClip = NULL;

      if (Dce->hrgnClip != NULL)
          RgnClip = REGION_LockRgn(Dce->hrgnClip);

      if (RgnClip)
      {
         IntGdiCombineRgn(RgnVisible, RgnVisible, RgnClip, RGN_AND);
         REGION_UnlockRgn(RgnClip);
      }
      else
      {
         if (RgnVisible != NULL)
         {
            REGION_Delete(RgnVisible);
         }
         RgnVisible = IntSysCreateRectpRgn(0, 0, 0, 0);
      }
   }
   else if ((Flags & DCX_EXCLUDERGN) && Dce->hrgnClip != NULL)
   {
       PREGION RgnClip = REGION_LockRgn(Dce->hrgnClip);
       IntGdiCombineRgn(RgnVisible, RgnVisible, RgnClip, RGN_DIFF);
       REGION_UnlockRgn(RgnClip);
   }

   Dce->DCXFlags &= ~DCX_DCEDIRTY;
   DwmBind(Dce->hDC, Window, Flags, RgnVisible);
   GdiSelectVisRgn(Dce->hDC, RgnVisible);
   /* Tell GDI driver */
   if (Window)
       IntEngWindowChanged(Window, WOC_RGN_CLIENT);

   if (RgnVisible != NULL)
   {
      REGION_Delete(RgnVisible);
   }
}

static INT FASTCALL
DceReleaseDC(DCE* dce, BOOL EndPaint)
{
   if (DCX_DCEBUSY != (dce->DCXFlags & (DCX_INDESTROY | DCX_DCEEMPTY | DCX_DCEBUSY)))
   {
      return 0;
   }

   /* Restore previous visible region */
   if (EndPaint)
   {
      DceUpdateVisRgn(dce, dce->pwndOrg, dce->DCXFlags);
   }

   if ((dce->DCXFlags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN)) &&
         ((dce->DCXFlags & DCX_CACHE) || EndPaint))
   {
      DceDeleteClipRgn(dce);
   }

   if (dce->DCXFlags & DCX_CACHE)
   {
      /* An idle cache entry must not retain a window section. */
      if (!IsListEmpty(&DwmDesktops))
          DwmBind(dce->hDC, NULL, 0, NULL);
      if (!(dce->DCXFlags & DCX_NORESETATTRS))
      {
         // Clean the DC
         if (!IntGdiCleanDC(dce->hDC)) return 0;

         if (dce->DCXFlags & DCX_DCEDIRTY)
         {
           /* Don't keep around invalidated entries
            * because SetDCState() disables hVisRgn updates
            * by removing dirty bit. */
           dce->hwndCurrent = 0;
           dce->pwndOrg  = NULL;
           dce->pwndClip = NULL;
           dce->DCXFlags &= DCX_CACHE;
           dce->DCXFlags |= DCX_DCEEMPTY;
         }
      }
      dce->DCXFlags &= ~DCX_DCEBUSY;
      TRACE("Exit!!!!! DCX_CACHE!!!!!!   hDC-> %p \n", dce->hDC);
      if (!GreSetDCOwner(dce->hDC, GDI_OBJ_HMGR_NONE))
         return 0;
      dce->ptiOwner = NULL; // Reset ownership.
      dce->ppiOwner = NULL;

#if 0 // Need to research and fix before this is a "growing" issue.
      if (++DCECache > 32)
      {
         ListEntry = LEDce.Flink;
         while (ListEntry != &LEDce)
         {
            pDCE = CONTAINING_RECORD(ListEntry, DCE, List);
            ListEntry = ListEntry->Flink;
            if (!(pDCE->DCXFlags & DCX_DCEBUSY))
            {  /* Free the unused cache DCEs. */
               DceFreeDCE(pDCE, TRUE);
            }
         }
      }
#endif
   }
   return 1; // Released!
}


HDC FASTCALL
UserGetDCEx(PWND Wnd OPTIONAL, HANDLE ClipRegion, ULONG Flags)
{
   PWND Parent;
   ULONG DcxFlags;
   DCE* Dce = NULL;
   BOOL UpdateClipOrigin = FALSE;
   BOOL bUpdateVisRgn = TRUE;
   HDC hDC = NULL;
   PPROCESSINFO ppi;
   PLIST_ENTRY ListEntry;

   if (NULL == Wnd)
   {
      Flags &= ~DCX_USESTYLE;
      Flags |= DCX_CACHE;
   }

   if (Flags & DCX_PARENTCLIP) Flags |= DCX_CACHE;

   // When GetDC is called with hWnd nz, DCX_CACHE & _WINDOW are clear w _USESTYLE set.
   if (Flags & DCX_USESTYLE)
   {
      Flags &= ~(DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS | DCX_PARENTCLIP);
      if (!(Flags & DCX_WINDOW)) // Not window rectangle
      {
         if (Wnd->pcls->style & CS_PARENTDC)
         {
            Flags |= DCX_PARENTCLIP;
         }

         if (!(Flags & DCX_CACHE) && // Not on the cheap wine list.
             !(Wnd->pcls->style & CS_OWNDC) )
         {
            if (!(Wnd->pcls->style & CS_CLASSDC))
            // The window is not POWNED or has any CLASS, so we are looking for cheap wine.
               Flags |= DCX_CACHE;
            else
            {
               if (Wnd->pcls->pdce) hDC = ((PDCE)Wnd->pcls->pdce)->hDC;
               TRACE("We have CLASS!!\n");
            }
         }

         if (Wnd->style & WS_CLIPSIBLINGS)
         {
            Flags |= DCX_CLIPSIBLINGS;
         }

         if (Wnd->style & WS_CLIPCHILDREN &&
             !(Wnd->style & WS_MINIMIZE))
         {
            Flags |= DCX_CLIPCHILDREN;
         }
         /* If minized with icon in the set, we are forced to be cheap! */
         if (Wnd->style & WS_MINIMIZE && Wnd->pcls->spicn)
         {
            Flags |= DCX_CACHE;
         }
      }
      else
      {
         if (Wnd->style & WS_CLIPSIBLINGS) Flags |= DCX_CLIPSIBLINGS;
         Flags |= DCX_CACHE;
      }
   }

   if (Flags & DCX_WINDOW) Flags &= ~DCX_CLIPCHILDREN;

   if (Flags & DCX_NOCLIPCHILDREN)
   {
      Flags |= DCX_CACHE;
      Flags &= ~(DCX_PARENTCLIP | DCX_CLIPCHILDREN);
   }

   Parent = (Wnd ? Wnd->spwndParent : NULL);

   if (NULL == Wnd || !(Wnd->style & WS_CHILD) || NULL == Parent)
   {
      Flags &= ~DCX_PARENTCLIP;
      Flags |= DCX_CLIPSIBLINGS;
   }

   /* It seems parent clip is ignored when clipping siblings or children */
   if (Flags & (DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN)) Flags &= ~DCX_PARENTCLIP;

   if (Flags & DCX_PARENTCLIP)
   {
      if ((Wnd->style & WS_VISIBLE) &&
          (Parent->style & WS_VISIBLE))
      {
         Flags &= ~DCX_CLIPCHILDREN;
         if (Parent->style & WS_CLIPSIBLINGS)
         {
            Flags |= DCX_CLIPSIBLINGS;
         }
      }
   }

   // Window nz, check to see if we still own this or it is just cheap wine tonight.
   if (!(Flags & DCX_CACHE))
   {
      if ( Wnd->head.pti != GetW32ThreadInfo())
         Flags |= DCX_CACHE; // Ah~ Not Powned! Forced to be cheap~
   }

   DcxFlags = Flags & DCX_CACHECOMPAREMASK;

   if (Flags & DCX_CACHE)
   { // Scan the cheap wine list for our match.
      DCE* DceEmpty = NULL;
      DCE* DceUnused = NULL;
      KeEnterCriticalRegion();
      ListEntry = LEDce.Flink;
      while (ListEntry != &LEDce)
      {
         Dce = CONTAINING_RECORD(ListEntry, DCE, List);
         ListEntry = ListEntry->Flink;
//
// The way I understand this, you can have more than one DC per window.
// Only one Owned if one was requested and saved and one Cached.
//
         if ((Dce->DCXFlags & (DCX_CACHE | DCX_DCEBUSY)) == DCX_CACHE)
         {
            DceUnused = Dce;
            if (Dce->DCXFlags & DCX_DCEEMPTY)
            {
               DceEmpty = Dce;
            }
            else if (Dce->hwndCurrent == (Wnd ? UserHMGetHandle(Wnd) : NULL) &&
                     ((Dce->DCXFlags & DCX_CACHECOMPAREMASK) == DcxFlags))
            {
               UpdateClipOrigin = TRUE;
               break;
            }
         }
         Dce = NULL; // Loop issue?
      }
      KeLeaveCriticalRegion();

      Dce = (DceEmpty == NULL) ? DceUnused : DceEmpty;

      if (Dce == NULL)
      {
         Dce = DceAllocDCE(NULL, DCE_CACHE_DC);
      }
      if (Dce == NULL) return NULL;

      Dce->hwndCurrent = (Wnd ? UserHMGetHandle(Wnd) : NULL);
      Dce->pwndOrg = Dce->pwndClip = Wnd;
   }
   else // If we are here, we are POWNED or having CLASS.
   {
      KeEnterCriticalRegion();
      ListEntry = LEDce.Flink;
      while (ListEntry != &LEDce)
      {
          Dce = CONTAINING_RECORD(ListEntry, DCE, List);
          ListEntry = ListEntry->Flink;

          // Skip Cache DCE entries.
          if (!(Dce->DCXFlags & DCX_CACHE))
          {
             // Check for Window handle than HDC match for CLASS.
             if (Dce->hwndCurrent == UserHMGetHandle(Wnd))
             {
                bUpdateVisRgn = FALSE;
                break;
             }
             else if (Dce->hDC == hDC) break;
          }
          Dce = NULL; // Loop issue?
      }
      KeLeaveCriticalRegion();

      if (Dce == NULL)
      {
         return(NULL);
      }

      if ( (Flags & (DCX_INTERSECTRGN|DCX_EXCLUDERGN)) &&
           (Dce->DCXFlags & (DCX_INTERSECTRGN|DCX_EXCLUDERGN)) )
      {
         DceDeleteClipRgn(Dce);
      }
   }
// First time use hax, need to use DceAllocDCE during window display init.
   if (NULL == Dce)
   {
      return(NULL);
   }

   if (!GreIsHandleValid(Dce->hDC))
   {
      ERR("FIXME: Got DCE with invalid hDC! %p\n", Dce->hDC);
      Dce->hDC = DceCreateDisplayDC();
      /* FIXME: Handle error */
   }

   Dce->DCXFlags = Flags | DCX_DCEBUSY;

   /*
    * Bump it up! This prevents the random errors in wine dce tests and with
    * proper bits set in DCX_CACHECOMPAREMASK.
    * Reference:
    *   https://reactos.org/archives/public/ros-dev/2008-July/010498.html
    *   https://reactos.org/archives/public/ros-dev/2008-July/010499.html
    */
   RemoveEntryList(&Dce->List);
   InsertHeadList(&LEDce, &Dce->List);

   /* Introduced in rev 6691 and modified later. */
   if ( (Flags & DCX_INTERSECTUPDATE) && !ClipRegion )
   {
      Flags |= DCX_INTERSECTRGN | DCX_KEEPCLIPRGN;
      Dce->DCXFlags |= DCX_INTERSECTRGN | DCX_KEEPCLIPRGN;
      ClipRegion = Wnd->hrgnUpdate;
      bUpdateVisRgn = TRUE;
   }

   if (ClipRegion == HRGN_WINDOW)
   {
      if (!(Flags & DCX_WINDOW))
      {
         Dce->hrgnClip = NtGdiCreateRectRgn(
             Wnd->rcClient.left,
             Wnd->rcClient.top,
             Wnd->rcClient.right,
             Wnd->rcClient.bottom);
      }
      else
      {
          Dce->hrgnClip = NtGdiCreateRectRgn(
              Wnd->rcWindow.left,
              Wnd->rcWindow.top,
              Wnd->rcWindow.right,
              Wnd->rcWindow.bottom);
      }
      Dce->DCXFlags &= ~DCX_KEEPCLIPRGN;
      bUpdateVisRgn = TRUE;
   }
   else if (ClipRegion != NULL)
   {
      if (Dce->hrgnClip != NULL)
      {
         ERR("Should not be called!!\n");
         GreDeleteObject(Dce->hrgnClip);
         Dce->hrgnClip = NULL;
      }
      Dce->hrgnClip = ClipRegion;
      bUpdateVisRgn = TRUE;
   }

   if (IntGdiSetHookFlags(Dce->hDC, DCHF_VALIDATEVISRGN)) bUpdateVisRgn = TRUE;

   DceSetDrawable(Wnd, Dce->hDC, Flags, UpdateClipOrigin);

   if (bUpdateVisRgn || !IsListEmpty(&DwmDesktops)) DceUpdateVisRgn(Dce, Wnd, Flags);

   if (Dce->DCXFlags & DCX_CACHE)
   {
      TRACE("ENTER!!!!!! DCX_CACHE!!!!!!   hDC-> %p\n", Dce->hDC);
      // Need to set ownership so Sync dcattr will work.
      GreSetDCOwner(Dce->hDC, GDI_OBJ_HMGR_POWNED);
      Dce->ptiOwner = GetW32ThreadInfo(); // Set the temp owning
   }

   if ( Wnd &&
        Wnd->ExStyle & WS_EX_LAYOUTRTL &&
       !(Flags & DCX_KEEPLAYOUT) )
   {
      NtGdiSetLayout(Dce->hDC, -1, LAYOUT_RTL);
   }

   if (Dce->DCXFlags & DCX_PROCESSOWNED)
   {
      ppi = PsGetCurrentProcessWin32Process();
      ppi->W32PF_flags |= W32PF_OWNDCCLEANUP;
      Dce->ptiOwner = NULL;
      Dce->ppiOwner = ppi;
   }

   return(Dce->hDC);
}

/***********************************************************************
 *           DceFreeDCE
 */
void FASTCALL
DceFreeDCE(PDCE pdce, BOOLEAN Force)
{
  BOOL Hit = FALSE;

  ASSERT(pdce != NULL);
  if (NULL == pdce) return;

  pdce->DCXFlags |= DCX_INDESTROY;

  if (Force &&
      GreGetObjectOwner(pdce->hDC) != GDI_OBJ_HMGR_POWNED)
  {
     TRACE("Change ownership for DCE! -> %p\n" , pdce);
     // NOTE: Windows sets W32PF_OWNDCCLEANUP and moves on.
     if (GreIsHandleValid(pdce->hDC))
     {
         GreSetDCOwner(pdce->hDC, GDI_OBJ_HMGR_POWNED);
     }
     else
     {
         ERR("Attempted to change ownership of an DCEhDC %p currently being destroyed!!!\n",
             pdce->hDC);
         Hit = TRUE;
     }
  }
  else
  {
     if (GreGetObjectOwner(pdce->hDC) == GDI_OBJ_HMGR_PUBLIC)
        GreSetDCOwner(pdce->hDC, GDI_OBJ_HMGR_POWNED);
  }

  if (!Hit) IntGdiDeleteDC(pdce->hDC, TRUE);

  if (pdce->hrgnClip && !(pdce->DCXFlags & DCX_KEEPCLIPRGN))
  {
      GreDeleteObject(pdce->hrgnClip);
      pdce->hrgnClip = NULL;
  }

  RemoveEntryList(&pdce->List);

  ExFreePoolWithTag(pdce, USERTAG_DCE);

  DCECount--;
  TRACE("Freed DCE's! %d \n", DCECount);
}

/***********************************************************************
 *           DceFreeWindowDCE
 *
 * Remove owned DCE and reset unreleased cache DCEs.
 */
void FASTCALL
DceFreeWindowDCE(PWND Window)
{
  PDCE pDCE;
  PLIST_ENTRY ListEntry;

  DWM_DESKTOP *Manager = DwmManager(Window);
  if (Manager)
  {
      DWM_SURFACE *Surface = DwmLookup(Manager, Window);
      if (Surface)
          DwmFreeSurface(Surface);
      KeSetEvent(Manager->Event, IO_NO_INCREMENT, FALSE);
      if (Manager->Server == UserHMGetHandle(Window) || Manager->Desktop == Window)
          DwmDetach(Manager);
  }

  if (DCECount <= 0)
  {
     ERR("FreeWindowDCE No Entry! %d\n",DCECount);
     return;
  }

  ListEntry = LEDce.Flink;
  while (ListEntry != &LEDce)
  {
     pDCE = CONTAINING_RECORD(ListEntry, DCE, List);
     ListEntry = ListEntry->Flink;
     if ( pDCE->hwndCurrent == UserHMGetHandle(Window) &&
          !(pDCE->DCXFlags & DCX_DCEEMPTY) )
     {
        if (!(pDCE->DCXFlags & DCX_CACHE)) /* Owned or Class DCE */
        {
           if (Window->pcls->style & CS_CLASSDC) /* Test Class first */
           {
              if (pDCE->DCXFlags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN)) /* Class DCE */
                 DceDeleteClipRgn(pDCE);
              // Update and reset Vis Rgn and clear the dirty bit.
              // Should release VisRgn than reset it to default.
              DceUpdateVisRgn(pDCE, Window, pDCE->DCXFlags);
              pDCE->DCXFlags = DCX_DCEEMPTY|DCX_CACHE;
              pDCE->hwndCurrent = 0;
              pDCE->pwndOrg = pDCE->pwndClip = NULL;

              TRACE("POWNED DCE going Cheap!! DCX_CACHE!! hDC-> %p \n",
                    pDCE->hDC);
              if (!GreSetDCOwner( pDCE->hDC, GDI_OBJ_HMGR_NONE))
              {
                  ERR("Fail Owner Switch hDC-> %p \n", pDCE->hDC);
                  break;
              }
              /* Do not change owner so thread can clean up! */
           }
           else if (Window->pcls->style & CS_OWNDC) /* Owned DCE */
           {
              DceFreeDCE(pDCE, FALSE);
              continue;
           }
           else
           {
              ERR("Not POWNED or CLASSDC hwndCurrent -> %p \n",
                  pDCE->hwndCurrent);
              // ASSERT(FALSE); /* bug 5320 */
           }
        }
        else
        {
           if (pDCE->DCXFlags & DCX_DCEBUSY) /* Shared cache DCE */
           {
              /* FIXME: AFAICS we are doing the right thing here so
               * this should be a TRACE. But this is best left as an ERR
               * because the 'application error' is likely to come from
               * another part of Wine (i.e. it's our fault after all).
               * We should change this to TRACE when ReactOS is more stable
               * (for 1.0?).
               */
              ERR("[%p] GetDC() without ReleaseDC()!\n", UserHMGetHandle(Window));
              DceReleaseDC(pDCE, FALSE);
           }
           pDCE->DCXFlags |= DCX_DCEEMPTY;
           pDCE->hwndCurrent = 0;
           pDCE->pwndOrg = pDCE->pwndClip = NULL;
        }
     }
  }
}

void FASTCALL
DceFreeClassDCE(PDCE pdceClass)
{
   PDCE pDCE;
   PLIST_ENTRY ListEntry;

   ListEntry = LEDce.Flink;
   while (ListEntry != &LEDce)
   {
       pDCE = CONTAINING_RECORD(ListEntry, DCE, List);
       ListEntry = ListEntry->Flink;
       if (pDCE == pdceClass)
       {
          DceFreeDCE(pDCE, TRUE); // Might have gone cheap!
       }
   }
}

void FASTCALL
DceFreeThreadDCE(PTHREADINFO pti)
{
   PDCE pDCE;
   PLIST_ENTRY ListEntry;

   for (ListEntry = DwmDesktops.Flink; ListEntry != &DwmDesktops; ListEntry = ListEntry->Flink)
  {
      DWM_DESKTOP *Manager = CONTAINING_RECORD(ListEntry, DWM_DESKTOP, Link);
      if (Manager->Owner == pti)
      {
          DwmDetach(Manager);
          break;
      }
  }

  ListEntry = LEDce.Flink;
   while (ListEntry != &LEDce)
   {
       pDCE = CONTAINING_RECORD(ListEntry, DCE, List);
       ListEntry = ListEntry->Flink;
       if (pDCE->ptiOwner == pti)
       {
          if (pDCE->DCXFlags & DCX_CACHE)
          {
             DceFreeDCE(pDCE, TRUE);
          }
       }
   }
}

VOID FASTCALL
DceEmptyCache(VOID)
{
   PDCE pDCE;
   PLIST_ENTRY ListEntry;

   ListEntry = LEDce.Flink;
   while (ListEntry != &LEDce)
   {
      pDCE = CONTAINING_RECORD(ListEntry, DCE, List);
      ListEntry = ListEntry->Flink;
      DceFreeDCE(pDCE, TRUE);
   }
}

VOID FASTCALL
DceResetActiveDCEs(PWND Window)
{
   DCE *pDCE;
   PDC dc;
   PWND CurrentWindow;
   INT DeltaX;
   INT DeltaY;
   PLIST_ENTRY ListEntry;

   if (NULL == Window)
   {
      return;
   }

   if (!IsListEmpty(&DwmDesktops))
   {
      DWM_DESKTOP *Manager = DwmManager(Window);
      if (Manager)
      {
         if (!(Window->style & WS_VISIBLE) || (Window->style & WS_MINIMIZE))
         {
            DWM_SURFACE *Surface = DwmLookup(Manager, Window);
            if (Surface)
                DwmFreeSurface(Surface);
         }
         KeSetEvent(Manager->Event, IO_NO_INCREMENT, FALSE);
      }
   }

   ListEntry = LEDce.Flink;
   while (ListEntry != &LEDce)
   {
      pDCE = CONTAINING_RECORD(ListEntry, DCE, List);
      ListEntry = ListEntry->Flink;
      if (0 == (pDCE->DCXFlags & (DCX_DCEEMPTY|DCX_INDESTROY)))
      {
         if (UserHMGetHandle(Window) == pDCE->hwndCurrent)
         {
            CurrentWindow = Window;
         }
         else
         {
            if (!pDCE->hwndCurrent)
            {
               /* Screen DCs use the desktop rectangle but have no window handle. */
               if (UserIsDesktopWindow(Window))
               {
                  DceUpdateVisRgn(pDCE, NULL, pDCE->DCXFlags);
                  IntGdiSetHookFlags(pDCE->hDC, DCHF_VALIDATEVISRGN);
               }
               continue;
            }
            CurrentWindow = UserGetWindowObject(pDCE->hwndCurrent);
            if (NULL == CurrentWindow)
            {
               continue;
            }
         }

         if (!IsListEmpty(&DwmDesktops) && (pDCE->DCXFlags & DCX_CACHE) &&
             !(pDCE->DCXFlags & DCX_DCEBUSY))
         {
            IntGdiSetHookFlags(pDCE->hDC, DCHF_INVALIDATEVISRGN);
            continue;
         }
         if (!GreIsHandleValid(pDCE->hDC) ||
             (dc = DC_LockDc(pDCE->hDC)) == NULL)
         {
            continue;
         }
         if (Window == CurrentWindow || IntIsChildWindow(Window, CurrentWindow))
         {
            if (pDCE->DCXFlags & DCX_WINDOW)
            {
               DeltaX = CurrentWindow->rcWindow.left - dc->erclWindow.left;
               DeltaY = CurrentWindow->rcWindow.top - dc->erclWindow.top;
               dc->ptlDCOrig.x = CurrentWindow->rcWindow.left;
               dc->ptlDCOrig.y = CurrentWindow->rcWindow.top;
            }
            else
            {
               DeltaX = CurrentWindow->rcClient.left - dc->erclWindow.left;
               DeltaY = CurrentWindow->rcClient.top - dc->erclWindow.top;
               dc->ptlDCOrig.x = CurrentWindow->rcClient.left;
               dc->ptlDCOrig.y = CurrentWindow->rcClient.top;
            }

            dc->erclWindow = (pDCE->DCXFlags & DCX_WINDOW) ? CurrentWindow->rcWindow : CurrentWindow->rcClient;
            DC_vSetBrushOrigin(dc, dc->dclevel.ptlBrushOrigin.x, dc->dclevel.ptlBrushOrigin.y);
            if (NULL != dc->dclevel.prgnClip)
            {
               REGION_bOffsetRgn(dc->dclevel.prgnClip, DeltaX, DeltaY);
               dc->fs |= DC_DIRTY_RAO;
            }
            if (NULL != pDCE->hrgnClip)
            {
               NtGdiOffsetRgn(pDCE->hrgnClip, DeltaX, DeltaY);
            }
         }
         DC_UnlockDc(dc);

         DceUpdateVisRgn(pDCE, CurrentWindow, pDCE->DCXFlags);
         IntGdiSetHookFlags(pDCE->hDC, DCHF_VALIDATEVISRGN);
      }
   }
}

HWND FASTCALL
IntWindowFromDC(HDC hDc)
{
  DCE *Dce;
  PLIST_ENTRY ListEntry;
  HWND Ret = NULL;

  ListEntry = LEDce.Flink;
  while (ListEntry != &LEDce)
  {
      Dce = CONTAINING_RECORD(ListEntry, DCE, List);
      ListEntry = ListEntry->Flink;
      if (Dce->hDC == hDc)
      {
         if (Dce->DCXFlags & DCX_INDESTROY)
            Ret = NULL;
         else
            Ret = Dce->hwndCurrent;
         break;
      }
  }
  return Ret;
}

INT FASTCALL
UserReleaseDC(PWND Window, HDC hDc, BOOL EndPaint)
{
  PDCE dce;
  PLIST_ENTRY ListEntry;
  INT nRet = 0;
  BOOL Hit = FALSE;

  TRACE("%p %p\n", Window, hDc);
  ListEntry = LEDce.Flink;
  while (ListEntry != &LEDce)
  {
     dce = CONTAINING_RECORD(ListEntry, DCE, List);
     ListEntry = ListEntry->Flink;
     if (dce->hDC == hDc)
     {
        Hit = TRUE;
        break;
     }
  }

  if ( Hit && (dce->DCXFlags & DCX_DCEBUSY))
  {
     nRet = DceReleaseDC(dce, EndPaint);
  }

  return nRet;
}

HDC FASTCALL
UserGetWindowDC(PWND Wnd)
{
  return UserGetDCEx(Wnd, 0, DCX_USESTYLE | DCX_WINDOW);
}

HWND FASTCALL
UserGethWnd( HDC hdc, PWNDOBJ *pwndo)
{
  EWNDOBJ* Clip;
  PWND Wnd;
  HWND hWnd;

  hWnd = IntWindowFromDC(hdc);

  if (hWnd && (Wnd = UserGetWindowObject(hWnd)))
  {
     Clip = (EWNDOBJ*)UserGetProp(Wnd, AtomWndObj, TRUE);

     if ( Clip && Clip->Hwnd == hWnd )
     {
        if (pwndo) *pwndo = (PWNDOBJ)Clip;
     }
  }
  return hWnd;
}

HDC APIENTRY
NtUserGetDCEx(HWND hWnd OPTIONAL, HANDLE ClipRegion, ULONG Flags)
{
  PWND Wnd=NULL;
  HDC Ret = NULL;

  TRACE("Enter NtUserGetDCEx: hWnd %p, ClipRegion %p, Flags %x.\n",
      hWnd, ClipRegion, Flags);
  UserEnterExclusive();

  if (hWnd && !(Wnd = UserGetWindowObject(hWnd)))
  {
      goto Exit; // Return NULL
  }
  if (Flags >= DCX_DWM_QUERY && Flags <= DCX_DWM_READY)
      Ret = DwmControl(Wnd, ClipRegion, Flags);
  else
      Ret = UserGetDCEx(Wnd, ClipRegion, Flags & ~DCX_LAYEREDWIN);

Exit:
  TRACE("Leave NtUserGetDCEx, ret=%p\n", Ret);
  UserLeave();
  return Ret;
}

/*
 * NtUserGetWindowDC
 *
 * The NtUserGetWindowDC function retrieves the device context (DC) for the
 * entire window, including title bar, menus, and scroll bars. A window device
 * context permits painting anywhere in a window, because the origin of the
 * device context is the upper-left corner of the window instead of the client
 * area.
 *
 * Status
 *    @implemented
 */
HDC APIENTRY
NtUserGetWindowDC(HWND hWnd)
{
  return NtUserGetDCEx(hWnd, 0, DCX_USESTYLE | DCX_WINDOW);
}

HDC APIENTRY
NtUserGetDC(HWND hWnd)
{
 TRACE("NtUGetDC -> %p:%x\n", hWnd, !hWnd ? DCX_CACHE | DCX_WINDOW : DCX_USESTYLE);

  return NtUserGetDCEx(hWnd, NULL, NULL == hWnd ? DCX_CACHE | DCX_WINDOW : DCX_USESTYLE);
}

/*!
 * Select logical palette into device context.
 * \param	hDC 				handle to the device context
 * \param	hpal				handle to the palette
 * \param	ForceBackground 	If this value is FALSE the logical palette will be copied to the device palette only when the application
 * 								is in the foreground. If this value is TRUE then map the colors in the logical palette to the device
 * 								palette colors in the best way.
 * \return	old palette
 *
 * \todo	implement ForceBackground == TRUE
*/
HPALETTE
APIENTRY
NtUserSelectPalette(HDC  hDC,
              HPALETTE  hpal,
       BOOL  ForceBackground)
{
    HPALETTE oldPal;
    UserEnterExclusive();
    // Implement window checks
    oldPal = GdiSelectPalette( hDC, hpal, ForceBackground);
    UserLeave();
    return oldPal;
}

/* EOF */
