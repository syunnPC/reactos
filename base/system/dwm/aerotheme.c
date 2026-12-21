/* SPDX-License-Identifier: GPL-2.0-or-later */
/* MinWin has no SCM to host the Themes service. USER ties API hook lifetime
 * to its installing process. Keep that owner independent from composition so
 * that terminating DWM never unloads UXTheme during a client paint. */
#include <windows.h>
#include <uxtheme.h>
#include <vssym32.h>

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
    HMODULE theme = GetModuleHandleW(L"uxtheme.dll");
    BOOL (WINAPI *install)(void), (WINAPI *uninstall)(void);
    WNDCLASSW wc = {0};
    MSG msg;
    HTHEME window;
    BOOL flatMenus, restoreMenus = FALSE;
    HIGHCONTRASTW contrast = {sizeof(contrast)};
    INT indices[COLOR_MENUBAR + 1], count = 0, i;
    COLORREF saved[COLOR_MENUBAR + 1], colors[COLOR_MENUBAR + 1];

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

    /* MinWin has no Appearance control panel to apply SysMetrics to GDI.
     * Respect the desktop background and the user's high contrast palette. */
    window = OpenThemeData(NULL, L"Window");
    if (window)
    {
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
            !(contrast.dwFlags & HCF_HIGHCONTRASTON))
        {
            if (SystemParametersInfoW(SPI_GETFLATMENU, 0, &flatMenus, 0) &&
                !flatMenus && GetThemeSysBool(window, TMT_FLATMENUS))
                restoreMenus = SystemParametersInfoW(SPI_SETFLATMENU, 0, (PVOID)TRUE, 0);
            for (i = 0; i <= COLOR_MENUBAR; ++i)
            {
                if (i == COLOR_BACKGROUND)
                    continue;
                saved[count] = GetSysColor(i);
                colors[count] = GetThemeSysColor(window, i);
                if (saved[count] != colors[count])
                    indices[count++] = i;
            }
            if (count && !SetSysColors(count, indices, colors))
                count = 0;
        }
        CloseThemeData(window);
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (restoreMenus)
        SystemParametersInfoW(SPI_SETFLATMENU, 0, NULL, 0);
    if (count)
        SetSysColors(count, indices, saved);
    uninstall();
    return 0;
}
