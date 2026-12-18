/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Compose native desktop layers into the Win32 paint region
 */

#include <reactos/subsys/surface.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>

#include "output.h"

typedef struct _SCENE
{
    HWND Target;
    RECT Area;
    NT_COMPOSE_LAYER *Layers;
    ULONG Count, Capacity;
    BOOL Failed;
} SCENE;

VOID
GetFrameRect(HWND Window, PFRAME Frame, PRECT Rect)
{
    LONG Width = Frame->Image.Width, Height = Frame->Image.Height;
    LONG Scaled;

    GetClientRect(Window, Rect);
    if (!Frame->Fit || IsRectEmpty(Rect) || !Width || !Height)
        return;
    if ((LONGLONG)Rect->right * Height > (LONGLONG)Rect->bottom * Width)
    {
        Scaled = max(1, MulDiv(Rect->bottom, Width, Height));
        Rect->left = (Rect->right - Scaled) / 2;
        Rect->right = Rect->left + Scaled;
    }
    else
    {
        Scaled = max(1, MulDiv(Rect->right, Height, Width));
        Rect->top = (Rect->bottom - Scaled) / 2;
        Rect->bottom = Rect->top + Scaled;
    }
}

static NT_COMPOSE_LAYER
MakeLayer(const NT_COMPOSE_IMAGE *Image, const RECT *Rect, const RECT *Area, BOOLEAN Alpha)
{
    NT_COMPOSE_LAYER Layer;

    Layer.Image = *Image;
    Layer.X = Rect->left - Area->left;
    Layer.Y = Rect->top - Area->top;
    Layer.Width = Rect->right - Rect->left;
    Layer.Height = Rect->bottom - Rect->top;
    Layer.Alpha = Alpha;
    return Layer;
}

/* EnumWindows visits the desktop from front to back. Stop at an opaque cover. */
static BOOL CALLBACK
CollectLayer(HWND Window, LPARAM Parameter)
{
    SCENE *Scene = (SCENE *)Parameter;
    PFRAME Frame;
    RECT Client, Rect, Intersection;
    static ULONG Black;
    static const NT_COMPOSE_IMAGE Matte = {&Black, 1, 1, 1};

    if (Scene->Target)
    {
        if (Scene->Target != Window)
            return TRUE;
        Scene->Target = NULL;
    }
    Frame = FindFrame(Window);
    if (!Frame || !Frame->Image.Pixels || !IsWindowVisible(Window) || IsIconic(Window))
        return TRUE;
    GetClientRect(Window, &Client);
    MapWindowPoints(Window, NULL, (PPOINT)&Client, 2);
    if (!IntersectRect(&Intersection, &Client, &Scene->Area))
        return TRUE;

    if (Scene->Count + 2 > Scene->Capacity)
    {
        ULONG Capacity = Scene->Capacity ? Scene->Capacity * 2 : 8;
        SIZE_T Bytes = (SIZE_T)Capacity * sizeof(*Scene->Layers);
        NT_COMPOSE_LAYER *Layers = Scene->Layers ? HeapReAlloc(GetProcessHeap(), 0, Scene->Layers, Bytes)
                                                 : HeapAlloc(GetProcessHeap(), 0, Bytes);
        if (!Layers)
        {
            Scene->Failed = TRUE;
            return FALSE;
        }
        Scene->Layers = Layers;
        Scene->Capacity = Capacity;
    }
    GetFrameRect(Window, Frame, &Rect);
    OffsetRect(&Rect, Client.left, Client.top);
    Scene->Layers[Scene->Count++] = MakeLayer(&Frame->Image, &Rect, &Scene->Area, Frame->Alpha);
    if (Frame->Alpha)
        return TRUE;
    if (!EqualRect(&Rect, &Client) && GetShellWindow() != Window)
        Scene->Layers[Scene->Count++] = MakeLayer(&Matte, &Client, &Scene->Area, FALSE);
    return !EqualRect(&Intersection, &Scene->Area);
}

static VOID
PaintScene(HDC Dc, const RECT *Area, ULONG Background, NT_COMPOSE_LAYER *Layers, ULONG Count)
{
    BITMAPINFO Bitmap = {0};
    PBITMAPINFOHEADER Header = &Bitmap.bmiHeader;
    NT_COMPOSE_IMAGE Output;
    PULONG Scratch = NULL;
    ULONG Index, Rows;
    LONG Y;

    Output.Width = Output.Pitch = Area->right - Area->left;
    Rows = Area->bottom - Area->top;
    if (!Output.Width || !Rows)
        return;
    /* An unscaled opaque frame can be sent directly to the device. */
    if (Count == 1 && !Layers->Alpha && !Layers->X && !Layers->Y && Layers->Image.Width == Output.Width &&
        Layers->Image.Height == Rows && Layers->Width == Output.Width && Layers->Height == Rows)
        Output.Pixels = Layers->Image.Pixels;
    else
    {
        /* Bound scratch space independently of desktop height. */
        Rows = min(Rows, max(1, (1024 * 1024 / sizeof(ULONG)) / Output.Width));
        if (!SurfaceValidSize(Output.Width, Rows))
            return;
        Scratch = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)Output.Width * Rows * sizeof(ULONG));
        if (!Scratch)
            return;
        Output.Pixels = Scratch;
        for (Index = 0; Index < Count / 2; ++Index)
        {
            NT_COMPOSE_LAYER Swap = Layers[Index];
            Layers[Index] = Layers[Count - 1 - Index];
            Layers[Count - 1 - Index] = Swap;
        }
    }
    Header->biSize = sizeof(*Header);
    Header->biWidth = Output.Width;
    Header->biPlanes = 1;
    Header->biBitCount = 32;
    for (Y = Area->top; Y < Area->bottom; Y += Output.Height)
    {
        Output.Height = min(Rows, (ULONG)(Area->bottom - Y));
        Header->biHeight = -(LONG)Output.Height;
        if (Scratch && !NT_SUCCESS(NtCompose(&Output, NULL, Background, Layers, Count)))
            break;
        SetDIBitsToDevice(
            Dc, Area->left, Y, Output.Width, Output.Height, 0, 0, 0, Output.Height, Output.Pixels, &Bitmap,
            DIB_RGB_COLORS);
        for (Index = 0; Index < Count; ++Index)
            Layers[Index].Y -= Output.Height;
    }
    if (Scratch)
        HeapFree(GetProcessHeap(), 0, Scratch);
}

VOID
PaintFrame(HWND Window, PFRAME Frame, ULONG Background)
{
    PAINTSTRUCT Paint;
    RECT Area, Rect;
    HDC Dc = BeginPaint(Window, &Paint);

    if (Frame->Image.Pixels && GetClipBox(Dc, &Area) > NULLREGION)
    {
        if (Frame->Alpha)
        {
            SCENE Scene = {0};
            Scene.Target = Window;
            Scene.Area = Area;
            MapWindowPoints(Window, NULL, (PPOINT)&Scene.Area, 2);
            EnumWindows(CollectLayer, (LPARAM)&Scene);
            if (!Scene.Failed && Scene.Count)
                PaintScene(Dc, &Area, Background, Scene.Layers, Scene.Count);
            if (Scene.Layers)
                HeapFree(GetProcessHeap(), 0, Scene.Layers);
        }
        else
        {
            NT_COMPOSE_LAYER Layer;
            GetFrameRect(Window, Frame, &Rect);
            Layer = MakeLayer(&Frame->Image, &Rect, &Area, FALSE);
            PaintScene(Dc, &Area, Background, &Layer, 1);
        }
    }
    EndPaint(Window, &Paint);
}
