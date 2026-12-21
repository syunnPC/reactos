/* SPDX-License-Identifier: GPL-2.0-or-later */
/* MinWin has no SCM to host the Themes service. USER ties API hook lifetime
 * to its installing process. Keep that owner independent from composition so
 * that terminating DWM never unloads UXTheme during a client paint. */
#include <windows.h>

static LRESULT CALLBACK
ThemeProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_DESTROY)
    {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

int WINAPI
wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    HMODULE theme = LoadLibraryW(L"uxtheme.dll");
    BOOL (WINAPI *install)(void), (WINAPI *uninstall)(void);
    WNDCLASSW wc = {0};
    MSG msg;

    if (!theme)
        return 1;

    install = (void *)GetProcAddress(theme, MAKEINTRESOURCEA(34));
    uninstall = (void *)GetProcAddress(theme, MAKEINTRESOURCEA(35));
    wc.lpfnWndProc = ThemeProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"ReactOS.MinWin.Theme";
    if (!install || !uninstall || !RegisterClassW(&wc) ||
        !CreateWindowW(wc.lpszClassName, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL) ||
        !install())
        return 1;

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    uninstall();
    return 0;
}
