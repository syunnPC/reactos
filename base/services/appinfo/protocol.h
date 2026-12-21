/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define APPINFO_PIPE L"\\\\.\\pipe\\ReactOS.AppInfo"
#define APPINFO_DESKTOP L"WinSta0\\Winlogon"

typedef struct
{
    WCHAR Image[MAX_PATH], Arguments[2048], Directory[MAX_PATH];
    DWORD Show;
} APPINFO_REQUEST;

typedef struct
{
    DWORD Error, ProcessHandle;
} APPINFO_REPLY;

/* Private, inherited section between the authority and consent.exe only. */
typedef struct
{
    APPINFO_REQUEST Request;
    WCHAR Requester[128];
    BOOL Credentials;
    WCHAR User[128], Password[128];
    DWORD Width, Height;
    DWORD Pixels[1];
} CONSENT_DATA;
