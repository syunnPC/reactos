/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <wingdi.h>
#include <winuser.h>
#include <stdio.h>
#include <wchar.h>
#define NTOS_MODE_USER
#include <ndk/lpcfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/setypes.h>
#include <ndk/sefuncs.h>

#define MW_MAX_ACCOUNTS 32
#define MW_PIPE L"\\\\.\\pipe\\MinWin.Logon"
#define MW_PROFILES L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList"
typedef enum { MwAdmin, MwUser, MwGuest } ROLE;
typedef enum { MwList, MwAdd, MwDelete, MwPassword, MwRunAs, MwSwitch, MwLock, MwLogoff } OPERATION;

typedef struct
{
    WCHAR Name[33];
    DWORD Rid, UnixId;
    ROLE Role;
    BOOL Active;
} ACCOUNT;

typedef struct
{
    OPERATION Operation;
    ROLE Role;
    WCHAR Name[33], Password[128], Command[1024];
} REQUEST;

typedef struct
{
    DWORD Error, Count;
    ACCOUNT Accounts[MW_MAX_ACCOUNTS];
} RESPONSE;

typedef struct
{
    SECURITY_ATTRIBUTES Attributes;
    SECURITY_DESCRIPTOR Descriptor;
    DWORD Acl[128];
} SECURITY;

typedef struct
{
    ACCOUNT Account;
    WCHAR SidString[96], DesktopName[64], Profile[MAX_PATH];
    PSID Sid;
    HANDLE Token, FullToken, Job, Shell[2];
    HDESK Desktop;
    LUID Logon;
    PWSTR Environment;
    DWORD Restart[2];
} SESSION;

BOOL SecurityFor(SECURITY *Security, PSID Sid, DWORD Rights, DWORD Inherit);
BOOL InitializeAccounts(VOID);
HANDLE GetMonitorPort(VOID);
DWORD ListAccounts(RESPONSE *Reply);
DWORD ChangeAccount(REQUEST *Request, PSID Caller, BOOL Admin);
DWORD Authenticate(PCWSTR Name, PCWSTR Password, ACCOUNT *Account);
BOOL CreateLogonToken(SESSION *Session);
NTSTATUS DeleteLogon(PLUID Logon);
BOOL InitializeStandaloneProfiles(VOID);
BOOL PrepareProfile(SESSION *Session);
VOID ReleaseProfile(PLUID Logon);
HWND InitializeLogon(VOID);
VOID ShowLogon(PCWSTR Name);
DWORD SignIn(PCWSTR Name, PCWSTR Password);
BOOL IsSignedIn(DWORD Rid);
