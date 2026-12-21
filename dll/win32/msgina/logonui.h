/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "resource.h"

/* Templates describe the expanded layout. Use the dialog's font for the offset. */
static inline VOID
SetLogonOptions(HWND Dialog, BOOL Expanded, INT ExtraHeight)
{
    const INT Buttons[] = {IDOK, IDCANCEL, IDC_LOGON_OPTIONS};
    const INT Options[] = {IDC_LOGON_DOMAINLABEL, IDC_LOGON_DOMAIN, IDC_LOGON_SHUTDOWN};
    RECT Rect, Units = {0, 0, 0, ExtraHeight};
    WCHAR Caption[80];
    INT Delta, Length;
    UINT i;
    HWND Button;

    MapDialogRect(Dialog, &Units);
    Delta = Expanded ? Units.bottom : -Units.bottom;
    Length = GetDlgItemTextW(Dialog, IDC_LOGON_OPTIONS, Caption, ARRAYSIZE(Caption));
    if (Length >= 2)
    {
        Caption[Length - 2] = Caption[Length - 1] = Expanded ? L'<' : L'>';
        SetDlgItemTextW(Dialog, IDC_LOGON_OPTIONS, Caption);
    }

    if (!Expanded)
    {
        for (i = 0; i < ARRAYSIZE(Options); ++i)
            ShowWindow(GetDlgItem(Dialog, Options[i]), SW_HIDE);
    }
    for (i = 0; i < ARRAYSIZE(Buttons); ++i)
    {
        Button = GetDlgItem(Dialog, Buttons[i]);
        GetWindowRect(Button, &Rect);
        MapWindowPoints(NULL, Dialog, (LPPOINT)&Rect, 2);
        SetWindowPos(Button, NULL, Rect.left, Rect.top + Delta, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    GetWindowRect(Dialog, &Rect);
    SetWindowPos(Dialog, NULL, Rect.left, Rect.top - Delta / 2,
                 Rect.right - Rect.left, Rect.bottom - Rect.top + Delta,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    if (Expanded)
    {
        for (i = 0; i < ARRAYSIZE(Options); ++i)
            ShowWindow(GetDlgItem(Dialog, Options[i]), SW_SHOW);
    }
    RedrawWindow(Dialog, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

/* Keep focused buttons on the dialog font when the default button changes. */
static inline INT_PTR
LogonButtonColor(HWND Dialog, HDC DC)
{
    HFONT Font = (HFONT)SendMessageW(Dialog, WM_GETFONT, 0, 0);
    if (Font)
        SelectObject(DC, Font);
    return (INT_PTR)GetSysColorBrush(COLOR_BTNFACE);
}

static inline BOOL
DrawLogonBitmap(HDC DC, const RECT *Rect, HBITMAP Bitmap)
{
    BITMAP Info;
    HDC Source;
    HGDIOBJ Old;
    BOOL Result;
    INT Mode;

    if (!Bitmap || !GetObjectW(Bitmap, sizeof(Info), &Info))
        return FALSE;
    Source = CreateCompatibleDC(DC);
    if (!Source)
        return FALSE;
    Old = SelectObject(Source, Bitmap);
    Mode = SetStretchBltMode(DC, COLORONCOLOR);
    Result = StretchBlt(DC, Rect->left, Rect->top, Rect->right - Rect->left, Rect->bottom - Rect->top,
                        Source, 0, 0, Info.bmWidth, Info.bmHeight, SRCCOPY);
    SetStretchBltMode(DC, Mode);
    SelectObject(Source, Old);
    DeleteDC(Source);
    return Result;
}
