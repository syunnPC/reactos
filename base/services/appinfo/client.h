/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "protocol.h"

static inline DWORD
AppInfoResolve(APPINFO_REQUEST *Request, PCWSTR Image, PCWSTR Arguments, PCWSTR Directory, DWORD Show)
{
    DWORD Length;
    if (!Image || !*Image)
        return ERROR_INVALID_PARAMETER;
    Length = SearchPathW(NULL, Image, L".exe", ARRAYSIZE(Request->Image), Request->Image, NULL);
    if (!Length || Length >= ARRAYSIZE(Request->Image))
    {
        Request->Image[0] = UNICODE_NULL;
        return ERROR_FILE_NOT_FOUND;
    }
    if (Arguments && wcslen(Arguments) >= ARRAYSIZE(Request->Arguments))
        return ERROR_INVALID_PARAMETER;
    Length = GetFullPathNameW(Directory && *Directory ? Directory : L".",
                              ARRAYSIZE(Request->Directory), Request->Directory, NULL);
    if (!Length || Length >= ARRAYSIZE(Request->Directory))
        return ERROR_BAD_PATHNAME;
    wcscpy(Request->Arguments, Arguments ? Arguments : L"");
    Request->Show = Show;
    return ERROR_SUCCESS;
}

static inline DWORD
AppInfoElevate(APPINFO_REQUEST *Request, HANDLE *Process)
{
    APPINFO_REPLY Reply;
    DWORD Bytes, Error;
    HANDLE Pipe = CreateFileW(APPINFO_PIPE, GENERIC_READ | FILE_WRITE_DATA, 0, NULL, OPEN_EXISTING,
                              SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (Pipe == INVALID_HANDLE_VALUE)
        return GetLastError();
    if (!WriteFile(Pipe, Request, sizeof(*Request), &Bytes, NULL) || Bytes != sizeof(*Request) ||
        !ReadFile(Pipe, &Reply, sizeof(Reply), &Bytes, NULL) || Bytes != sizeof(Reply))
        Error = ERROR_BROKEN_PIPE;
    else
    {
        Error = Reply.Error;
        if (!Error)
            *Process = UlongToHandle(Reply.ProcessHandle);
    }
    CloseHandle(Pipe);
    return Error;
}
