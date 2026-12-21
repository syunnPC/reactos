/* SPDX-License-Identifier: GPL-2.0-or-later */
/* MinWin has no SCM to host the Themes service. USER ties API hook lifetime
 * to its installing process. Keep that owner independent from composition so
 * that terminating DWM never unloads UXTheme during a client paint. */
#include <windows.h>

static BOOL (WINAPI *UninstallThemeHooks)(void);

static LRESULT CALLBACK
ThemeProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_DESTROY)
    {
        UninstallThemeHooks();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

int WINAPI
wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    HMODULE theme = LoadLibraryW(L"uxtheme.dll");
    BOOL (WINAPI *install)(void);
    WNDCLASSW wc = {0};
    MSG msg;

    if (!theme || FindWindowW(L"ReactOS.MinWin.Theme", NULL))
        return 1;

    install = (void *)GetProcAddress(theme, MAKEINTRESOURCEA(34));
    UninstallThemeHooks = (void *)GetProcAddress(theme, MAKEINTRESOURCEA(35));
    wc.lpfnWndProc = ThemeProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"ReactOS.MinWin.Theme";
    if (!install || !UninstallThemeHooks || !RegisterClassW(&wc) ||
        !install())
        return 1;

    if (!CreateWindowW(wc.lpszClassName, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL))
    {
        UninstallThemeHooks();
        return 1;
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    FreeLibrary(theme);
    return 0;
}
