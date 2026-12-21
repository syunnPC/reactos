/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "protocol.h"

typedef struct
{
    APPINFO_REQUEST Request;
    APPINFO_REPLY Reply;
    HANDLE Process, Token;
    TOKEN_STATISTICS Statistics;
    BYTE User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    TOKEN_ELEVATION_TYPE Type;
} APPINFO_CLIENT;

typedef DWORD (*APPINFO_DISPATCH)(APPINFO_CLIENT *Client);
typedef DWORD (*APPINFO_AUTHORIZE)(CONSENT_DATA *Data, PVOID Context, PHANDLE Token, PVOID *Environment);

HANDLE AppInfoListen(APPINFO_DISPATCH Dispatch);
DWORD AppInfoLaunch(APPINFO_CLIENT *Client, HDESK Secure, HDESK Desktop, PWSTR DesktopName,
                    PCWSTR Name, HANDLE Job, APPINFO_AUTHORIZE Authorize, PVOID Context);
