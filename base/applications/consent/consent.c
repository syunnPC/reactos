/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <stdlib.h>
#include <wchar.h>
#include <reactos/rosbrand.h>
#include "logonui.h"
#include "../../services/appinfo/protocol.h"

static CONSENT_DATA *Data;
static HBITMAP Banner, Stripe;

static LRESULT CALLBACK
Backdrop(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    if (Message == WM_PAINT)
    {
        PAINTSTRUCT Paint;
        BITMAPINFO Info = {{sizeof(BITMAPINFOHEADER)}};
        HDC Dc = BeginPaint(Window, &Paint);
        Info.bmiHeader.biWidth = Data->Width;
        Info.bmiHeader.biHeight = -(LONG)Data->Height;
        Info.bmiHeader.biPlanes = 1;
        Info.bmiHeader.biBitCount = 32;
        SetDIBitsToDevice(Dc, 0, 0, Data->Width, Data->Height, 0, 0, 0,
                          Data->Height, Data->Pixels, &Info, DIB_RGB_COLORS);
        EndPaint(Window, &Paint);
        return 0;
    }
    return DefWindowProcW(Window, Message, WParam, LParam);
}

static INT_PTR CALLBACK
Prompt(HWND Dialog, UINT Message, WPARAM WParam, LPARAM LParam)
{
    DRAWITEMSTRUCT *Item;
    switch (Message)
    {
        case WM_INITDIALOG:
            SetDlgItemTextW(Dialog, 101, Data->Request.Image);
            SetDlgItemTextW(Dialog, 102, *Data->Request.Arguments ? Data->Request.Arguments : L"(none)");
            SetDlgItemTextW(Dialog, 103, Data->Requester);
            if (Data->Credentials)
            {
                SendDlgItemMessageW(Dialog, 104, EM_SETLIMITTEXT, ARRAYSIZE(Data->User) - 1, 0);
                SendDlgItemMessageW(Dialog, 105, EM_SETLIMITTEXT, ARRAYSIZE(Data->Password) - 1, 0);
            }
            SetForegroundWindow(Dialog);
            SetFocus(GetDlgItem(Dialog, Data->Credentials ? 104 : IDCANCEL));
            return FALSE;
        case WM_DRAWITEM:
            Item = (DRAWITEMSTRUCT *)LParam;
            return DrawLogonBitmap(Item->hDC, &Item->rcItem, Item->CtlID == IDC_BAR ? Stripe : Banner);
        case WM_CTLCOLORBTN:
            return LogonButtonColor(Dialog, (HDC)WParam);
        case WM_COMMAND:
            if (LOWORD(WParam) == IDYES && HIWORD(WParam) == BN_CLICKED)
            {
                if (Data->Credentials)
                {
                    if (!GetDlgItemTextW(Dialog, 104, Data->User, ARRAYSIZE(Data->User)))
                        return TRUE;
                    GetDlgItemTextW(Dialog, 105, Data->Password, ARRAYSIZE(Data->Password));
                    SetDlgItemTextW(Dialog, 105, L"");
                }
                EndDialog(Dialog, IDYES);
                return TRUE;
            }
            if (LOWORD(WParam) != IDCANCEL)
                break;
            /* Fall through */
        case WM_CLOSE:
            EndDialog(Dialog, IDCANCEL);
            return TRUE;
    }
    return FALSE;
}

int WINAPI
wWinMain(HINSTANCE Instance, HINSTANCE Previous, PWSTR Command, int Show)
{
    WNDCLASSW Class = {0};
    HWND Background;
    HMODULE Brand;
    WCHAR Desktop[64];
    BYTE User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    HANDLE Token, Mapping;
    DWORD Size;
    BOOL System;
    INT_PTR Result = IDCANCEL;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
        return ERROR_CANCELLED;
    System = GetTokenInformation(Token, TokenUser, User, sizeof(User), &Size) &&
             IsWellKnownSid(((PTOKEN_USER)User)->User.Sid, WinLocalSystemSid);
    CloseHandle(Token);
    if (!System || !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                                               Desktop, sizeof(Desktop), &Size) || _wcsicmp(Desktop, L"Winlogon"))
        return ERROR_CANCELLED;
    Mapping = UlongToHandle(wcstoul(Command, NULL, 10));
    Data = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    if (!Data)
        return ERROR_CANCELLED;
    CloseHandle(Mapping);
    Brand = LoadLibraryExW(L"rosbrand.dll", NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (Brand)
    {
        Banner = LoadImageW(Brand, MAKEINTRESOURCEW(IDB_BRAND_BANNER), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
        Stripe = LoadImageW(Brand, MAKEINTRESOURCEW(IDB_BRAND_BANNERLINE), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
        FreeLibrary(Brand);
    }
    Class.hInstance = Instance;
    Class.lpszClassName = L"ConsentBackdrop";
    Class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    Class.lpfnWndProc = Backdrop;
    if (RegisterClassW(&Class))
    {
        Background = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, Class.lpszClassName, NULL,
                                     WS_POPUP | WS_VISIBLE, 0, 0, Data->Width, Data->Height,
                                     NULL, NULL, Instance, NULL);
        if (Background)
        {
            UpdateWindow(Background);
            Result = DialogBoxW(Instance, MAKEINTRESOURCEW(Data->Credentials ? 2 : 1), Background, Prompt);
            DestroyWindow(Background);
        }
    }
    UnmapViewOfFile(Data);
    return Result == IDYES ? IDYES : ERROR_CANCELLED;
}
