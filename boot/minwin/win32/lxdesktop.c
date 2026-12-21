/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Launch the Linux desktop in the interactive session
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include "lxlaunch.h"

static LRESULT CALLBACK
EditorProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    HWND Edit = GetDlgItem(Window, 1);

    switch (Message)
    {
        case WM_CREATE:
            Edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", NULL,
                                   WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                                   0, 0, 0, 0, Window, (HMENU)1, GetModuleHandleW(NULL), NULL);
            if (!Edit)
                return -1;
            SendMessageW(Edit, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), FALSE);
            SendMessageW(Edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
            return 0;
        case WM_SIZE:
            MoveWindow(Edit, 0, 0, LOWORD(lParam), HIWORD(lParam), TRUE);
            return 0;
        case WM_SETFOCUS:
            SetFocus(Edit);
            return 0;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static HWND
CreateEditor(VOID)
{
    WNDCLASSW Class = {0};
    INT Width = GetSystemMetrics(SM_CXSCREEN);
    INT Left = Width >= 1366 ? 1000 : Width >= 1024 ? 840 : 680;

    Class.lpfnWndProc = EditorProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    Class.lpszClassName = L"MinWinEditor";
    if (!RegisterClassW(&Class))
        return NULL;
    Left = min(Left, Width - 220);
    return CreateWindowW(Class.lpszClassName, L"ReactOS Win32 Editor", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                         Left, 24, Width - Left - 20, 300, NULL, NULL, Class.hInstance, NULL);
}

VOID WINAPI
DesktopMain(VOID)
{
    LaunchLinux(L"lxdesktop.sh", L"", wcsstr(GetCommandLineW(), L"--demo") ? CreateEditor : NULL);
}
