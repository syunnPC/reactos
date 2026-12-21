/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interactive logon on the secure desktop
 */
#include "accounts.h"

static HWND Dialog;
static RESPONSE Users;

static VOID
Banner(DRAWITEMSTRUCT *Item)
{
    RECT Rect = Item->rcItem;
    HBRUSH Blue = CreateSolidBrush(RGB(0, 48, 102));
    HFONT Font = CreateFontW(-26, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             0, 0, DEFAULT_QUALITY, DEFAULT_PITCH, L"Tahoma");
    HGDIOBJ Old = SelectObject(Item->hDC, Font);
    FillRect(Item->hDC, &Rect, Blue);
    SetBkMode(Item->hDC, TRANSPARENT);
    SetTextColor(Item->hDC, RGB(255, 255, 255));
    Rect.left += 16;
    Rect.right -= 16;
    DrawTextW(Item->hDC, L"ReactOS", -1, &Rect, DT_SINGLELINE | DT_VCENTER);
    SelectObject(Item->hDC, Old);
    SetTextColor(Item->hDC, RGB(192, 220, 255));
    DrawTextW(Item->hDC, L"MinWin", -1, &Rect, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    DeleteObject(Font);
    DeleteObject(Blue);
}

VOID
ShowLogon(PCWSTR Name)
{
    static PCWSTR const Roles[] = {L"Administrator", L"Standard user", L"Guest"};
    WCHAR Text[112];
    DWORD i, Selected = 0;
    HWND Combo = GetDlgItem(Dialog, 102);
    SendMessageW(Combo, CB_RESETCONTENT, 0, 0);
    if (!ListAccounts(&Users))
    {
        for (i = 0; i < Users.Count; ++i)
        {
            ACCOUNT *Account = &Users.Accounts[i];
            _swprintf(Text, L"%s  (%s)%s", Account->Name, Roles[Account->Role],
                      Account->Active ? L"  [Signed in]" : L"");
            SendMessageW(Combo, CB_ADDSTRING, 0, (LPARAM)Text);
            if (Name ? !_wcsicmp(Name, Account->Name) : Account->Rid == 500)
                Selected = i;
        }
    }
    SendMessageW(Combo, CB_SETCURSEL, Selected, 0);
    SetDlgItemTextW(Dialog, 103, L"");
    SetDlgItemTextW(Dialog, 104, Name ? L"Enter your password to unlock, or select another user." : L"");
    ShowWindow(Dialog, SW_SHOW);
    SetForegroundWindow(Dialog);
    SetFocus(GetDlgItem(Dialog, 103));
}

static INT_PTR CALLBACK
LogonProc(HWND Window, UINT Message, WPARAM Param, LPARAM Data)
{
    WCHAR Password[128], Text[96];
    DWORD Error, Index;
    switch (Message)
    {
        case WM_INITDIALOG:
            SendDlgItemMessageW(Window, 103, EM_SETLIMITTEXT, ARRAYSIZE(Password) - 1, 0);
            return TRUE;
        case WM_DRAWITEM:
            Banner((DRAWITEMSTRUCT *)Data);
            return TRUE;
        case WM_CLOSE:
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(Param) == IDCANCEL || (LOWORD(Param) == 102 && HIWORD(Param) == CBN_SELCHANGE))
            {
                SetDlgItemTextW(Window, 103, L"");
                SetDlgItemTextW(Window, 104, L"");
                if (LOWORD(Param) == IDCANCEL)
                    SetFocus(GetDlgItem(Window, 103));
                return TRUE;
            }
            if (LOWORD(Param) != IDOK)
                return FALSE;
            Index = SendDlgItemMessageW(Window, 102, CB_GETCURSEL, 0, 0);
            if (Index >= Users.Count)
                return TRUE;
            GetDlgItemTextW(Window, 103, Password, ARRAYSIZE(Password));
            SetDlgItemTextW(Window, 103, L"");
            SetDlgItemTextW(Window, 104, L"Logging on...");
            UpdateWindow(GetDlgItem(Window, 104));
            Error = SignIn(Users.Accounts[Index].Name, Password);
            SecureZeroMemory(Password, sizeof(Password));
            if (!Error)
                ShowWindow(Window, SW_HIDE);
            else
            {
                _swprintf(Text, L"Unable to start the desktop (error %lu).", Error);
                SetDlgItemTextW(Window, 104, Error == ERROR_LOGON_FAILURE ?
                                L"The user name or password is incorrect. Please try again." : Text);
                SetFocus(GetDlgItem(Window, 103));
            }
            return TRUE;
    }
    return FALSE;
}

HWND
InitializeLogon(VOID)
{
    Dialog = CreateDialogW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(100), NULL, LogonProc);
    if (Dialog)
        ShowLogon(NULL);
    return Dialog;
}
