/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Minimal Win32 guests exercising stdcall across the compatibility gate. */
#include <windows.h>

VOID WINAPI
GuestEntry(VOID)
{
#ifdef TEST_GUI
    HGDIOBJ Brush = GetStockObject(WHITE_BRUSH);
    int Width = GetSystemMetrics(SM_CXSCREEN);
    HWND Window = CreateWindowExW(0, L"STATIC", L"WoW64", WS_POPUP, 0, 0, 128, 64,
                                  NULL, NULL, NULL, NULL);
    RECT Rect;
    HDC Dc;
    BOOL Drawn;

    if (!Window || !GetClientRect(Window, &Rect) || Rect.right != 128)
        ExitProcess(2);
    Dc = GetDC(Window);
    Drawn = Dc && TextOutW(Dc, 4, 4, L"translated", 10);
    if (Dc)
        ReleaseDC(Window, Dc);
    ExitProcess(DestroyWindow(Window) && Drawn && Brush && Width > 0 ? 42 : 1);
#else
    static const char Message[] = "translated\n";
    DWORD Written = 0;
    BOOL Ok = WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), Message, sizeof(Message) - 1, &Written, NULL);
    ExitProcess(Ok && Written == sizeof(Message) - 1 ? 42 : 1);
#endif
}
