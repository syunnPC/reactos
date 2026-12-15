/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Windowed terminal for native standard streams
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wincon.h>
#include <wingdi.h>
#include <winuser.h>
#include <winnls.h>
#include <ntddkbd.h>

#define NTOS_MODE_USER
#include <reactos/libs/ntcon.h>
#include "screen.h"

static BLUE_SCREEN Screen;
static BLUE_FRAMEBUFFER Frame;
static BITMAPINFO Bitmap;
static CRITICAL_SECTION Lock;
static HWND Terminal;
static HANDLE Keyboard;

static VOID
PaintTerminal(HWND Window)
{
    PAINTSTRUCT Paint;
    HDC Dc = BeginPaint(Window, &Paint);
    UCHAR Bits[BLUE_FONT_HEIGHT];
    ULONG i;

    EnterCriticalSection(&Lock);
    for (i = 0; i < Screen.Columns * Screen.Rows; ++i)
    {
        if (!Screen.Cells[i].Dirty)
            continue;
        ScrGetBitmap(&Screen, i, Bits);
        ScrPaintCell(&Frame, i % Screen.Columns, i / Screen.Columns, Bits, Screen.CharAttribute);
        Screen.Cells[i].Dirty = FALSE;
    }
    LeaveCriticalSection(&Lock);

    SetDIBitsToDevice(
        Dc, 0, 0, Bitmap.bmiHeader.biWidth, -Bitmap.bmiHeader.biHeight, 0, 0, 0, -Bitmap.bmiHeader.biHeight, Frame.Base,
        &Bitmap, DIB_RGB_COLORS);
    EndPaint(Window, &Paint);
}

static VOID
SendKey(LPARAM Param)
{
    KEYBOARD_INPUT_DATA Input = {0};
    WORD Repeat = LOWORD(Param);
    WCHAR Key;
    CHAR Bytes[4];
    DWORD Count;
    int Length;

    Input.MakeCode = LOBYTE(HIWORD(Param));
    if (HIWORD(Param) & KF_EXTENDED)
        Input.Flags |= KEY_E0;
    if (HIWORD(Param) & KF_UP)
        Input.Flags |= KEY_BREAK;

    while (Repeat--)
    {
        if (!NtConTranslateInput(&Input, &Key))
            continue;
        do
        {
            Length = WideCharToMultiByte(CP_UTF8, 0, &Key, 1, Bytes, sizeof(Bytes), NULL, NULL);
            if (!WriteFile(Keyboard, Bytes, Length, &Count, NULL))
                return;
        } while (NtConTranslateInput(NULL, &Key));
    }
}

static LRESULT CALLBACK
TerminalProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    switch (Message)
    {
        case WM_PAINT:
            PaintTerminal(Window);
            return 0;

        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            if (wParam == VK_F4 && (HIWORD(lParam) & KF_ALTDOWN))
                break;
            SendKey(lParam);
            return 0;

        case WM_KILLFOCUS:
        {
            KEYBOARD_INPUT_DATA Input = {0};
            WCHAR Key;

            /* Modifier releases can be delivered to another window. */
            Input.MakeCode = KEYBOARD_OVERRUN_MAKE_CODE;
            NtConTranslateInput(&Input, &Key);
            return 0;
        }

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

/* A byte-mode pipe can split a UTF-8 sequence at any byte. */
static ULONG
CompletePrefix(PCCH Buffer, ULONG Length)
{
    ULONG i = Length;
    UCHAR Byte;

    while (i && Length - i < 3)
    {
        Byte = Buffer[--i];
        if ((Byte & 0xC0) == 0x80)
            continue;
        if (Byte >= 0xC2 && Byte <= 0xF4 && Length - i < (Byte < 0xE0 ? 2 : Byte < 0xF0 ? 3 : 4))
            return i;
        break;
    }
    return Length;
}

static DWORD WINAPI
ReadOutput(PVOID Parameter)
{
    CHAR Buffer[4096];
    WCHAR Text[RTL_NUMBER_OF(Buffer)];
    DWORD Read, Pending = 0;
    ULONG Length, Chars;

    while (ReadFile(Parameter, Buffer + Pending, sizeof(Buffer) - Pending, &Read, NULL))
    {
        Pending += Read;
        Length = CompletePrefix(Buffer, Pending);
        if (!Length)
            continue;
        Chars = MultiByteToWideChar(CP_UTF8, 0, Buffer, Length, Text, RTL_NUMBER_OF(Text));
        if (!Chars)
            break;
        Pending -= Length;
        RtlMoveMemory(Buffer, Buffer + Length, Pending);

        EnterCriticalSection(&Lock);
        Screen.Cells[Screen.CursorY * Screen.Columns + Screen.CursorX].Dirty = TRUE;
        ScrWriteText(&Screen, Text, Chars * sizeof(WCHAR), TRUE);
        Screen.Cells[Screen.CursorY * Screen.Columns + Screen.CursorX].Dirty = TRUE;
        LeaveCriticalSection(&Lock);
        InvalidateRect(Terminal, NULL, FALSE);
    }
    return 0;
}

BOOL
CreateTerminal(PHANDLE Input, PHANDLE Output)
{
    WNDCLASSW Class = {0};
    RECT Work, Border = {0};
    DWORD Style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    LONG Width, Height;
    HANDLE Reader, Thread;

    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &Work, 0) || !AdjustWindowRect(&Border, Style, FALSE))
        return FALSE;

    Width = Border.right - Border.left;
    Height = Border.bottom - Border.top;
    Screen.Columns = min(80, (Work.right - Work.left - Width) / BLUE_FONT_WIDTH);
    Screen.Rows = min(25, (Work.bottom - Work.top - Height) / BLUE_FONT_HEIGHT);
    Screen.Mode = ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT;
    Screen.CharAttribute = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    Screen.CursorVisible = TRUE;
    Screen.CursorSize = 20;
    Screen.Cells = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Screen.Columns * Screen.Rows * sizeof(*Screen.Cells));

    Bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    Bitmap.bmiHeader.biWidth = Screen.Columns * BLUE_FONT_WIDTH;
    Bitmap.bmiHeader.biHeight = -Screen.Rows * BLUE_FONT_HEIGHT;
    Bitmap.bmiHeader.biPlanes = 1;
    Bitmap.bmiHeader.biBitCount = 32;
    Frame.Scale = 1;
    Frame.BytesPerPixel = 4;
    Frame.Stride = Bitmap.bmiHeader.biWidth * Frame.BytesPerPixel;
    Frame.Palette[Screen.CharAttribute] = RGB(192, 192, 192);
    Frame.Base = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, -Bitmap.bmiHeader.biHeight * Frame.Stride);
    if (!Screen.Cells || !Frame.Base)
        return FALSE;
    InitializeCriticalSection(&Lock);

    Class.lpfnWndProc = TerminalProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    Class.lpszClassName = L"MinWinTerminal";
    if (!RegisterClassW(&Class) || !CreatePipe(Input, &Keyboard, NULL, 0) || !CreatePipe(&Reader, Output, NULL, 0))
        return FALSE;

    Terminal = CreateWindowW(
        Class.lpszClassName, L"ReactOS Native Shell", Style | WS_VISIBLE, Work.left, Work.top,
        Width + Bitmap.bmiHeader.biWidth, Height - Bitmap.bmiHeader.biHeight, NULL, NULL, Class.hInstance, NULL);
    if (!Terminal)
        return FALSE;

    Thread = CreateThread(NULL, 0, ReadOutput, Reader, 0, NULL);
    if (!Thread)
        return FALSE;
    CloseHandle(Thread);
    return TRUE;
}
