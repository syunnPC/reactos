/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/ldrfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/umfuncs.h>

NTSTATUS NTAPI
Wow64WinCall(PCSTR Name, PULONG Args, PULONG Result)
{
    typedef int (WINAPI *MESSAGE_BOX)(HWND, PCWSTR, PCWSTR, UINT);
    typedef LONG (WINAPI *METRICS)(int);
    typedef HGDIOBJ (WINAPI *STOCK_OBJECT)(int);
    typedef BOOL (WINAPI *DELETE_OBJECT)(HGDIOBJ);
    typedef HWND (WINAPI *CREATE_WINDOW)(DWORD, PCWSTR, PCWSTR, DWORD, int, int, int, int,
                                         HWND, HMENU, HINSTANCE, PVOID);
    typedef BOOL (WINAPI *DESTROY_WINDOW)(HWND);
    typedef BOOL (WINAPI *GET_CLIENT_RECT)(HWND, PRECT);
    typedef HDC (WINAPI *GET_DC)(HWND);
    typedef int (WINAPI *RELEASE_DC)(HWND, HDC);
    typedef BOOL (WINAPI *TEXT_OUT)(HDC, int, int, PCWSTR, int);
    UNICODE_STRING Module;
    ANSI_STRING Function;
    PVOID Dll, Proc;
    NTSTATUS Status;
    BOOLEAN User = !strcmp(Name, "MessageBoxW") || !strcmp(Name, "GetSystemMetrics") ||
                   !strcmp(Name, "CreateWindowExW") || !strcmp(Name, "DestroyWindow") ||
                   !strcmp(Name, "GetClientRect") || !strcmp(Name, "GetDC") || !strcmp(Name, "ReleaseDC");

    if (!User && strcmp(Name, "GetStockObject") && strcmp(Name, "DeleteObject") && strcmp(Name, "TextOutW"))
        return STATUS_NOT_IMPLEMENTED;
    RtlInitUnicodeString(&Module, User ? L"user32.dll" : L"gdi32.dll");
    Status = LdrGetDllHandle(NULL, NULL, &Module, &Dll);
    if (!NT_SUCCESS(Status))
        Status = LdrLoadDll(NULL, NULL, &Module, &Dll);
    if (!NT_SUCCESS(Status))
        return Status;
    RtlInitAnsiString(&Function, Name);
    Status = LdrGetProcedureAddress(Dll, &Function, 0, &Proc);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!strcmp(Name, "MessageBoxW"))
        *Result = ((MESSAGE_BOX)Proc)(LongToHandle(Args[0]), UlongToPtr(Args[1]), UlongToPtr(Args[2]), Args[3]);
    else if (!strcmp(Name, "GetSystemMetrics"))
        *Result = ((METRICS)Proc)(Args[0]);
    else if (!strcmp(Name, "GetStockObject"))
        *Result = HandleToUlong(((STOCK_OBJECT)Proc)(Args[0]));
    else if (!strcmp(Name, "CreateWindowExW"))
        *Result = HandleToUlong(((CREATE_WINDOW)Proc)(Args[0], UlongToPtr(Args[1]), UlongToPtr(Args[2]),
                                Args[3], Args[4], Args[5], Args[6], Args[7], LongToHandle(Args[8]),
                                LongToHandle(Args[9]), UlongToPtr(Args[10]), UlongToPtr(Args[11])));
    else if (!strcmp(Name, "DestroyWindow"))
        *Result = ((DESTROY_WINDOW)Proc)(LongToHandle(Args[0]));
    else if (!strcmp(Name, "GetClientRect"))
        *Result = ((GET_CLIENT_RECT)Proc)(LongToHandle(Args[0]), UlongToPtr(Args[1]));
    else if (!strcmp(Name, "GetDC"))
        *Result = HandleToUlong(((GET_DC)Proc)(LongToHandle(Args[0])));
    else if (!strcmp(Name, "ReleaseDC"))
        *Result = ((RELEASE_DC)Proc)(LongToHandle(Args[0]), LongToHandle(Args[1]));
    else if (!strcmp(Name, "TextOutW"))
        *Result = ((TEXT_OUT)Proc)(LongToHandle(Args[0]), Args[1], Args[2], UlongToPtr(Args[3]), Args[4]);
    else
        *Result = ((DELETE_OBJECT)Proc)(LongToHandle(Args[0]));
    return STATUS_SUCCESS;
}
