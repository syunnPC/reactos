/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Decorated desktop layers and clipped framebuffer updates
 */

#include "desktop.h"
#include "screen.h"

NT_DISPLAY Display;
NT_COMPOSE_LAYER Wallpaper;
RECT Screen;
POINT Cursor;

static RECT Dirty[64];
static ULONG DirtyCount;
static NT_COMPOSE_LAYER *Layers;
static ULONG Count, Capacity;
static ULONG Black, Rim = 0x172739, Active = 0x175997, Inactive = 0x566677;
static ULONG Buttons[3][BUTTON * BUTTON];
static ULONG Arrow[CURSOR_HEIGHT * CURSOR_WIDTH];

VOID
Invalidate(RECT Rect)
{
    ULONG Index;

    Rect.left = max(Rect.left, 0);
    Rect.top = max(Rect.top, 0);
    Rect.right = min(Rect.right, Screen.right);
    Rect.bottom = min(Rect.bottom, Screen.bottom);
    if (Rect.left >= Rect.right || Rect.top >= Rect.bottom)
        return;

    for (Index = 0; Index < DirtyCount; ++Index)
    {
        RECT *Old = &Dirty[Index];
        if (Rect.left >= Old->left && Rect.right <= Old->right &&
            Rect.top >= Old->top && Rect.bottom <= Old->bottom)
            return;
        if (Rect.left <= Old->left && Rect.right >= Old->right &&
            Rect.top <= Old->top && Rect.bottom >= Old->bottom)
        {
            *Old = Dirty[--DirtyCount];
            --Index;
        }
    }
    if (DirtyCount < ARRAYSIZE(Dirty))
        Dirty[DirtyCount++] = Rect;
    else
    {
        /* Bound bookkeeping for fragmented client damage without dropping pixels. */
        Dirty[0].left = min(Dirty[0].left, Rect.left);
        Dirty[0].top = min(Dirty[0].top, Rect.top);
        Dirty[0].right = max(Dirty[0].right, Rect.right);
        Dirty[0].bottom = max(Dirty[0].bottom, Rect.bottom);
    }
}

VOID
InvalidateCaption(PCLIENT Window)
{
    RECT Rect = Window->Rect;

    if (!Visible(Window) || !HasFrame(Window))
        return;
    Rect.bottom = Rect.top;
    Rect.top -= CAPTION;
    Invalidate(Rect);
}

static RECT
Fit(RECT Rect, const NT_COMPOSE_IMAGE *Image)
{
    LONG Width = Rect.right - Rect.left, Height = Rect.bottom - Rect.top;
    LONG Scaled;

    if ((LONGLONG)Width * Image->Height > (LONGLONG)Height * Image->Width)
    {
        Scaled = max(1, ((LONGLONG)Height * Image->Width + Image->Height / 2) / Image->Height);
        Rect.left += (Width - Scaled) / 2;
        Rect.right = Rect.left + Scaled;
    }
    else
    {
        Scaled = max(1, ((LONGLONG)Width * Image->Height + Image->Width / 2) / Image->Width);
        Rect.top += (Height - Scaled) / 2;
        Rect.bottom = Rect.top + Scaled;
    }
    return Rect;
}

RECT
ImageRect(PCLIENT Window)
{
    return Window->Fit ? Fit(Window->Rect, &Window->Frame.Image) : Window->Rect;
}

NTSTATUS
SetTitle(PCLIENT Window, PWSTR Text, ULONG Bytes)
{
    BLUE_SCREEN Line = {0};
    NT_COMPOSE_IMAGE Image = {0};
    ULONG Index, X, Y;
    UCHAR Bits[BLUE_FONT_HEIGHT];

    if (Bytes)
    {
        /* Allow two cells per UTF-16 unit and keep the cursor off the last glyph. */
        Line.Columns = Bytes + 1;
        Line.Rows = 1;
        Line.Cells = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Line.Columns * sizeof(BLUE_CELL));
        if (!Line.Cells)
            return STATUS_NO_MEMORY;
        ScrWriteText(&Line, Text, Bytes, TRUE);
        Image.Width = Image.Pitch = Line.CursorX * BLUE_FONT_WIDTH;
        Image.Height = BLUE_FONT_HEIGHT;
        if (Image.Width)
        {
            Image.Pixels = RtlAllocateHeap(RtlGetProcessHeap(), 0, Image.Width * Image.Height * sizeof(ULONG));
            if (!Image.Pixels)
            {
                FreeMemory(Line.Cells);
                return STATUS_NO_MEMORY;
            }
        }
        for (Index = 0; Index < Line.CursorX; ++Index)
        {
            ScrGetBitmap(&Line, Index, Bits);
            for (Y = 0; Y < BLUE_FONT_HEIGHT; ++Y)
            {
                PULONG Row = Image.Pixels + Y * Image.Pitch + Index * BLUE_FONT_WIDTH;
                for (X = 0; X < BLUE_FONT_WIDTH; ++X)
                    Row[X] = (Bits[Y] & (0x80 >> X)) ? 0xFFFFFFFF : 0;
            }
        }
        FreeMemory(Line.Cells);
    }
    FreeMemory(Window->Title.Pixels);
    Window->Title = Image;
    return STATUS_SUCCESS;
}

VOID
InitializeDesktop(VOID)
{
    static const CHAR *Shape[] = {
        "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X",
        "X.......X", "X........X", "X.........X", "X......XXXXX", "X...X..X",
        "X..XX..X", "X.X  X..X", "XX   X..X", "      X..X", "       XX"
    };
    ULONG X, Y;

    Screen.right = Display.Image.Width;
    Screen.bottom = Display.Image.Height;
    Cursor.x = Screen.right / 2;
    Cursor.y = Screen.bottom / 2;
    for (Y = 0; Y < CURSOR_HEIGHT; ++Y)
    {
        for (X = 0; Shape[Y][X]; ++X)
        {
            CHAR C = Shape[Y][X];
            Arrow[Y * CURSOR_WIDTH + X] = C == 'X' ? 0xFF102030 : C == '.' ? 0xFFFFFFFF : 0;
        }
    }
    for (Y = 0; Y < BUTTON; ++Y)
    {
        for (X = 0; X < BUTTON; ++X)
        {
            ULONG Index = Y * BUTTON + X;
            BOOLEAN Inside = X >= 7 && X <= 16 && Y >= 7 && Y <= 16;
            BOOLEAN Cross = X == Y || X + Y == 23 || X + 1 == Y || X + Y == 22;

            Buttons[0][Index] = Inside && Cross ? 0xFFFFFF : 0xBD3943;
            Buttons[1][Index] = Inside && (X == 7 || X == 16 || Y <= 8 || Y == 16) ? 0xFFFFFFFF : 0;
            Buttons[2][Index] = Inside && Y >= 15 ? 0xFFFFFFFF : 0;
        }
    }
    Invalidate(Screen);
}

static VOID
AddLayer(NT_COMPOSE_IMAGE Image, BOOLEAN Alpha, LONG X, LONG Y, ULONG Width, ULONG Height)
{
    NT_COMPOSE_LAYER *Layer = &Layers[Count++];

    Layer->Image = Image;
    Layer->Alpha = Alpha;
    Layer->X = X;
    Layer->Y = Y;
    Layer->Width = Width;
    Layer->Height = Height;
}

static VOID
Fill(PULONG Color, LONG X, LONG Y, ULONG Width, ULONG Height)
{
    NT_COMPOSE_IMAGE Solid = {Color, 1, 1, 1};
    AddLayer(Solid, FALSE, X, Y, Width, Height);
}

static VOID
Decorate(PCLIENT Window)
{
    RECT R = Window->Rect;
    LONG Width = R.right - R.left, Height = R.bottom - R.top;
    LONG X = R.left + 5, Y = R.top - CAPTION, End = R.right;
    ULONG Index;

    /* Keep the client area uncovered so alpha can reveal lower windows. */
    Fill(&Rim, R.left - BORDER, Y - BORDER, Width + 2 * BORDER, BORDER);
    Fill(&Rim, R.left - BORDER, R.bottom, Width + 2 * BORDER, BORDER);
    Fill(&Rim, R.left - BORDER, Y, BORDER, Height + CAPTION);
    Fill(&Rim, R.right, Y, BORDER, Height + CAPTION);
    Fill(Window == Focus ? &Active : &Inactive, R.left, Y, Width, CAPTION);
    for (Index = 0; Index < ARRAYSIZE(Buttons) && End - R.left >= BUTTON; ++Index)
    {
        NT_COMPOSE_IMAGE Button = {Buttons[Index], BUTTON, BUTTON, BUTTON};
        End -= BUTTON;
        AddLayer(Button, Index != 0, End, Y + 1, BUTTON, BUTTON);
    }
    if (Window->Icon.Image.Pixels && End - X >= 20)
    {
        AddLayer(Window->Icon.Image, Window->Icon.Alpha, X, Y + 5, 16, 16);
        X += 21;
    }
    if (Window->Title.Pixels && End - X >= BLUE_FONT_WIDTH)
    {
        NT_COMPOSE_IMAGE Text = Window->Title;
        Text.Width = min(Text.Width, (ULONG)(End - X) / BLUE_FONT_WIDTH * BLUE_FONT_WIDTH);
        AddLayer(Text, TRUE, X, Y + (CAPTION - BLUE_FONT_HEIGHT) / 2, Text.Width, Text.Height);
    }
}

static VOID
AddImage(const NT_COMPOSE_LAYER *Layer, RECT Rect)
{
    AddLayer(Layer->Image, Layer->Alpha, Rect.left, Rect.top, Rect.right - Rect.left, Rect.bottom - Rect.top);
}

NTSTATUS
PaintDesktop(VOID)
{
    PLIST_ENTRY Entry;
    ULONG Index, Needed = 2;
    BOOLEAN GuestCursor = FALSE;
    NT_COMPOSE_IMAGE Pointer = {Arrow, CURSOR_WIDTH, CURSOR_HEIGHT, CURSOR_WIDTH};
    NTSTATUS Status;

    if (!DirtyCount)
        return STATUS_SUCCESS;
    /* Wallpaper, pointer, and at most ten decorations, matte and image per window. */
    for (Entry = Windows.Flink; Entry != &Windows; Entry = Entry->Flink)
        Needed += 12;
    if (Capacity < Needed)
    {
        NT_COMPOSE_LAYER *New = RtlAllocateHeap(RtlGetProcessHeap(), 0, Needed * sizeof(*Layers));
        if (!New)
            return STATUS_NO_MEMORY;
        FreeMemory(Layers);
        Layers = New;
        Capacity = Needed;
    }

    Count = 0;
    if (Wallpaper.Image.Pixels)
        AddImage(&Wallpaper, Fit(Screen, &Wallpaper.Image));
    for (Entry = Windows.Flink; Entry != &Windows; Entry = Entry->Flink)
    {
        PCLIENT Window = WindowFromLink(Entry);
        RECT R = Window->Rect;
        if (!Visible(Window))
            continue;
        if (HasFrame(Window))
            Decorate(Window);
        if (Window->Fit && !Window->Frame.Alpha)
            Fill(&Black, R.left, R.top, R.right - R.left, R.bottom - R.top);
        R = ImageRect(Window);
        AddImage(&Window->Frame, R);
        if (Window == Focus && Window->GuestCursor && Window->Frame.Image.Pixels &&
            Cursor.x >= R.left && Cursor.x < R.right && Cursor.y >= R.top && Cursor.y < R.bottom)
            GuestCursor = TRUE;
        else if (GuestCursor)
        {
            R = WindowBounds(Window);
            if (Cursor.x >= R.left && Cursor.x < R.right && Cursor.y >= R.top && Cursor.y < R.bottom)
                GuestCursor = FALSE;
        }
    }
    if (!GuestCursor)
        AddLayer(Pointer, TRUE, Cursor.x, Cursor.y, CURSOR_WIDTH, CURSOR_HEIGHT);
    for (Index = 0; Index < DirtyCount; ++Index)
    {
        RECT R = Dirty[Index];
        NT_SURFACE_RECT Area = {R.left, R.top, R.right - R.left, R.bottom - R.top};

        Status = NtCompose(&Display.Image, &Area, 0x26546A, Layers, Count);
        if (NT_SUCCESS(Status))
            Status = NtDisplayPresent(&Display, &Area);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    DirtyCount = 0;
    return STATUS_SUCCESS;
}
