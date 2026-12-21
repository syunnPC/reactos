/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interactive logon on the secure desktop
 */
#include "accounts.h"
#include <ndk/exfuncs.h>
#include <reactos/rosbrand.h>
#include "cad.h"
#include "logonui.h"

static HWND Dialog, Welcome;
static HBITMAP Banner, Stripe;
static RESPONSE Users;
static BOOL Expanded;

typedef struct
{
    PCWSTR Name;
    BOOL CanSwitch;
} SECURITY_DIALOG;

static BOOL
DrawHeader(DRAWITEMSTRUCT *Item)
{
    if (Item->CtlID != IDC_ROSLOGO && Item->CtlID != IDC_BAR)
        return FALSE;
    return DrawLogonBitmap(Item->hDC, &Item->rcItem, Item->CtlID == IDC_BAR ? Stripe : Banner);
}

static VOID
Options(BOOL Show)
{
    Expanded = Show;
    if (!Show)
        ShowWindow(GetDlgItem(Dialog, IDC_STATUS_MESSAGE), SW_HIDE);
    SetLogonOptions(Dialog, Show, 36);
    if (Show)
        ShowWindow(GetDlgItem(Dialog, IDC_STATUS_MESSAGE), SW_SHOW);
}

static VOID
SelectUser(DWORD Index)
{
    if (Index < Users.Count)
        SetDlgItemTextW(Dialog, IDC_LOGON_USERNAME, Users.Accounts[Index].Name);
    SetDlgItemTextW(Dialog, IDC_LOGON_PASSWORD, L"");
    SetFocus(GetDlgItem(Dialog, IDC_LOGON_PASSWORD));
}

VOID
ShowCredentials(VOID)
{
    ShowWindow(Welcome, SW_HIDE);
    ShowWindow(Dialog, SW_SHOW);
    SetForegroundWindow(Dialog);
    SetFocus(GetDlgItem(Dialog, IDC_LOGON_PASSWORD));
}

VOID
ShowLogon(PCWSTR Name)
{
    WCHAR Text[112], Computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD Size = ARRAYSIZE(Computer);
    DWORD i, Selected = 0;
    HWND Combo = GetDlgItem(Dialog, IDC_LOGON_DOMAIN);
    BOOL Bypass = IsSasDisabled();

    if (Expanded)
        Options(FALSE);
    SetWindowTextW(Dialog, Name ? L"Unlock Computer" : L"Log On to ReactOS");
    SetDlgItemTextW(Dialog, IDC_STATUS_MESSAGE, Bypass ? L"Ctrl+Alt+Delete is not required to log on."
                                                      : L"Ctrl+Alt+Delete is required to log on.");
    SendMessageW(Combo, CB_RESETCONTENT, 0, 0);
    if (!GetComputerNameW(Computer, &Size))
        wcscpy(Computer, L"MINWIN");
    if (!GetMonitorPort())
        SendMessageW(Combo, CB_ADDSTRING, 0, (LPARAM)Computer);
    else if (!ListAccounts(&Users))
    {
        for (i = 0; i < Users.Count; ++i)
        {
            ACCOUNT *Account = &Users.Accounts[i];
            _swprintf(Text, L"%s\\%s%s", Computer, Account->Name,
                      Account->Active ? L"  [Signed in]" : L"");
            SendMessageW(Combo, CB_ADDSTRING, 0, (LPARAM)Text);
            if (Name ? !_wcsicmp(Name, Account->Name) : Account->Rid == 500)
                Selected = i;
        }
    }
    SendMessageW(Combo, CB_SETCURSEL, Selected, 0);
    SelectUser(Selected);
    if (Bypass)
        ShowCredentials();
    else
    {
        ShowWindow(Dialog, SW_HIDE);
        SetWindowTextW(Welcome, Name ? L"Computer Locked" : L"Welcome to ReactOS");
        SetDlgItemTextW(Welcome, IDC_WELCOME_HELP, Name ? L"Press Ctrl+Alt+Delete to unlock this computer."
                                                       : L"Press Ctrl+Alt+Delete to begin.");
        ShowWindow(Welcome, SW_SHOW);
        SetForegroundWindow(Welcome);
    }
}

static VOID
ShutDown(HWND Window)
{
    BOOLEAN Old;
    NTSTATUS Status;
    if (MessageBoxW(Window, L"Are you sure you want to shut down ReactOS?", L"Shut Down ReactOS",
                    MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
        return;
    Status = RtlAdjustPrivilege(SE_SHUTDOWN_PRIVILEGE, TRUE, FALSE, &Old);
    if (NT_SUCCESS(Status))
    {
        Status = NtShutdownSystem(ShutdownPowerOff);
        RtlAdjustPrivilege(SE_SHUTDOWN_PRIVILEGE, Old, FALSE, &Old);
    }
    if (!NT_SUCCESS(Status))
        MessageBoxW(Window, L"Unable to shut down ReactOS.", L"Shut Down ReactOS", MB_ICONERROR);
}

static INT_PTR CALLBACK
NoticeProc(HWND Window, UINT Message, WPARAM Param, LPARAM Data)
{
    switch (Message)
    {
        case WM_DRAWITEM:
            return DrawHeader((DRAWITEMSTRUCT *)Data);
        case WM_CLOSE:
        case WM_COMMAND:
            return TRUE;
    }
    return FALSE;
}

static INT_PTR CALLBACK
SecurityProc(HWND Window, UINT Message, WPARAM Param, LPARAM Data)
{
    WCHAR Text[96];
    const SECURITY_DIALOG *Info = (const SECURITY_DIALOG *)Data;
    switch (Message)
    {
        case WM_CTLCOLORBTN:
            return LogonButtonColor(Window, (HDC)Param);
        case WM_INITDIALOG:
            _swprintf(Text, L"You are logged on as %s.", Info->Name);
            SetDlgItemTextW(Window, IDC_SECURITY_MESSAGE, Text);
            EnableWindow(GetDlgItem(Window, IDC_SECURITY_SWITCH), Info->CanSwitch);
            return TRUE;
        case WM_DRAWITEM:
            return DrawHeader((DRAWITEMSTRUCT *)Data);
        case WM_COMMAND:
            EndDialog(Window, LOWORD(Param));
            return TRUE;
    }
    return FALSE;
}

INT_PTR
ShowSecurity(PCWSTR Name, BOOL CanSwitch)
{
    SECURITY_DIALOG Info = {Name, CanSwitch};
    return DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_SECURITY), NULL,
                           SecurityProc, (LPARAM)&Info);
}

static INT_PTR CALLBACK
LogonProc(HWND Window, UINT Message, WPARAM Param, LPARAM Data)
{
    WCHAR Name[33], Password[128], Text[96];
    DWORD Error;
    switch (Message)
    {
        case WM_CTLCOLORBTN:
            return LogonButtonColor(Window, (HDC)Param);
        case WM_INITDIALOG:
            SendDlgItemMessageW(Window, IDC_LOGON_USERNAME, EM_SETLIMITTEXT, ARRAYSIZE(Name) - 1, 0);
            SendDlgItemMessageW(Window, IDC_LOGON_PASSWORD, EM_SETLIMITTEXT, ARRAYSIZE(Password) - 1, 0);
            return TRUE;
        case WM_DRAWITEM:
            return DrawHeader((DRAWITEMSTRUCT *)Data);
        case WM_CLOSE:
            return TRUE;
        case WM_COMMAND:
            if (!IsWindowVisible(Window))
                return TRUE;
            switch (LOWORD(Param))
            {
                case IDC_LOGON_OPTIONS:
                    Options(!Expanded);
                    return TRUE;
                case IDC_LOGON_DOMAIN:
                    if (HIWORD(Param) == CBN_SELCHANGE)
                        SelectUser(SendDlgItemMessageW(Window, IDC_LOGON_DOMAIN, CB_GETCURSEL, 0, 0));
                    return TRUE;
                case IDC_LOGON_SHUTDOWN:
                    SetDlgItemTextW(Window, IDC_LOGON_PASSWORD, L"");
                    ShutDown(Window);
                    return TRUE;
                case IDCANCEL:
                    ShowLogon(NULL);
                    return TRUE;
                case IDOK:
                    break;
                default:
                    return FALSE;
            }
            GetDlgItemTextW(Window, IDC_LOGON_USERNAME, Name, ARRAYSIZE(Name));
            GetDlgItemTextW(Window, IDC_LOGON_PASSWORD, Password, ARRAYSIZE(Password));
            SetDlgItemTextW(Window, IDC_LOGON_PASSWORD, L"");
            Error = SignIn(Name, Password);
            SecureZeroMemory(Password, sizeof(Password));
            if (!Error)
                ShowWindow(Window, SW_HIDE);
            else
            {
                _swprintf(Text, L"Unable to start the desktop (error %lu).", Error);
                MessageBoxW(Window, Error == ERROR_LOGON_FAILURE ?
                            L"The user name or password is incorrect. Please try again." : Text,
                            L"Log On to ReactOS", MB_ICONWARNING);
                SetFocus(GetDlgItem(Window, IDC_LOGON_PASSWORD));
            }
            return TRUE;
    }
    return FALSE;
}

HWND
InitializeLogon(VOID)
{
    HMODULE Brand = LoadLibraryExW(L"rosbrand.dll", NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (Brand)
    {
        Banner = LoadImageW(Brand, MAKEINTRESOURCEW(IDB_BRAND_BANNER), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
        Stripe = LoadImageW(Brand, MAKEINTRESOURCEW(IDB_BRAND_BANNERLINE), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
        FreeLibrary(Brand);
    }
    Welcome = CreateDialogW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_WELCOME), NULL, NoticeProc);
    Dialog = CreateDialogW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_LOGON), NULL, LogonProc);
    if (!Welcome || !Dialog)
        return NULL;
    Options(FALSE);
    ShowLogon(NULL);
    return Dialog;
}
