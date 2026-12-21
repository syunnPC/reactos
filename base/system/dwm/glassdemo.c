/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <windows.h>
#include <dwmapi.h>

HRESULT WINAPI DwmQueryThumbnailSourceSize(HTHUMBNAIL, SIZE *);

static LRESULT CALLBACK
DemoProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DWMCOMPOSITIONCHANGED)
        InvalidateRect(hwnd, NULL, TRUE);
    if (msg == WM_PAINT)
    {
        static const WCHAR title[] = L"ReactOS    /    Live preview";
        BOOL enabled = FALSE;
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);
        DwmIsCompositionEnabled(&enabled);
        FillRect(dc, &r, GetStockObject(enabled ? BLACK_BRUSH : WHITE_BRUSH));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(13, 46, 80));
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        if (enabled)
            TextOutW(dc, 24, 14, title, ARRAYSIZE(title) - 1);
        else
            DrawTextW(dc, L"Composition is disabled", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_DESTROY)
    {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI
wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    WNDCLASSW wc = {0};
    HWND hwnd, source = FindWindowW(L"Notepad", NULL);
    HTHUMBNAIL thumbnail;
    MARGINS margins = {24, 24, 40, 24};
    DWM_BLURBEHIND blur = {DWM_BB_ENABLE | DWM_BB_BLURREGION, TRUE};
    DWM_THUMBNAIL_PROPERTIES props = {0};
    RECT client;
    SIZE size;
    BOOL enabled;
    MSG msg;

    if (FAILED(DwmIsCompositionEnabled(&enabled)) || !enabled || !source)
        return 1;
    wc.lpfnWndProc = DemoProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"GlassPreview";
    if (!RegisterClassW(&wc))
        return 2;
    hwnd = CreateWindowW(wc.lpszClassName, L"ReactOS Glass", WS_OVERLAPPEDWINDOW,
                         280, 185, 468, 338, NULL, NULL, instance, NULL);
    if (!hwnd || !GetClientRect(hwnd, &client))
        return 3;
    blur.hRgnBlur = CreateRoundRectRgn(10, 10, client.right - 10, client.bottom - 10, 16, 16);
    if (!blur.hRgnBlur || FAILED(DwmExtendFrameIntoClientArea(hwnd, &margins)) ||
        FAILED(DwmEnableBlurBehindWindow(hwnd, &blur)) ||
        FAILED(DwmRegisterThumbnail(hwnd, source, &thumbnail)) ||
        FAILED(DwmQueryThumbnailSourceSize(thumbnail, &size)) || size.cx <= 0 || size.cy <= 0)
        return 3;
    DeleteObject(blur.hRgnBlur);
    props.dwFlags = DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION;
    props.fVisible = TRUE;
    SetRect(&props.rcDestination, 24, 40, client.right - 24, client.bottom - 24);
    if (FAILED(DwmUpdateThumbnailProperties(thumbnail, &props)))
        return 4;
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    if (FAILED(DwmFlush()))
        return 5;
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DwmUnregisterThumbnail(thumbnail);
    return 0;
}
