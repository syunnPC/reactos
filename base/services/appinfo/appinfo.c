/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <wingdi.h>
#include <winuser.h>
#include <winsvc.h>
#include <userenv.h>
#include <stdio.h>
#include <wchar.h>
#include "policy.h"
#include "broker.h"

static SERVICE_STATUS_HANDLE StatusHandle;
static SERVICE_STATUS Status = {SERVICE_WIN32_SHARE_PROCESS, SERVICE_START_PENDING};

typedef struct
{
    HANDLE Logon, Full;
    PVOID Environment;
} AUTHORIZATION;

static BOOL
GetIdentity(HANDLE Token, PLUID Id, PTOKEN_USER User, DWORD UserSize)
{
    TOKEN_STATISTICS Statistics;
    DWORD Size;
    if (!GetTokenInformation(Token, TokenStatistics, &Statistics, sizeof(Statistics), &Size) ||
        !GetTokenInformation(Token, TokenUser, User, UserSize, &Size))
        return FALSE;
    *Id = Statistics.AuthenticationId;
    return TRUE;
}

static HANDLE
GetFullToken(HANDLE Limited)
{
    BYTE First[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE], Second[sizeof(First)];
    WCHAR Name[64];
    HANDLE Section, Process, Token = NULL;
    LUA_TOKEN_REFERENCE *Reference;
    LUID Id, Other;
    DWORD Size;
    TOKEN_ELEVATION_TYPE Type;
    if (!GetIdentity(Limited, &Id, (PTOKEN_USER)First, sizeof(First)))
        return NULL;
    LuaSectionName(Name, Id);
    Section = OpenFileMappingW(FILE_MAP_READ, FALSE, Name);
    if (!Section)
        return NULL;
    Reference = MapViewOfFile(Section, FILE_MAP_READ, 0, 0, sizeof(*Reference));
    if (Reference)
    {
        Process = OpenProcess(PROCESS_DUP_HANDLE, FALSE, Reference->ProcessId);
        if (Process)
        {
            if (!DuplicateHandle(Process, Reference->Token, GetCurrentProcess(), &Token,
                                 TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY, FALSE, 0))
                Token = NULL;
            CloseHandle(Process);
        }
        UnmapViewOfFile(Reference);
    }
    CloseHandle(Section);
    if (Token && (!GetIdentity(Token, &Other, (PTOKEN_USER)Second, sizeof(Second)) ||
                  Id.HighPart != Other.HighPart || Id.LowPart != Other.LowPart ||
                  !EqualSid(((PTOKEN_USER)First)->User.Sid, ((PTOKEN_USER)Second)->User.Sid) ||
                  !GetTokenInformation(Token, TokenElevationType, &Type, sizeof(Type), &Size) ||
                  Type != TokenElevationTypeFull))
    {
        CloseHandle(Token);
        Token = NULL;
    }
    return Token;
}

static DWORD
Authorize(CONSENT_DATA *Data, PVOID Context, PHANDLE Token, PVOID *Environment)
{
    AUTHORIZATION *Auth = Context;
    TOKEN_ELEVATION_TYPE Type;
    DWORD Size;
    if (Data->Credentials)
    {
        BOOL Ok = LogonUserW(Data->User, L".", Data->Password, LOGON32_LOGON_INTERACTIVE,
                             LOGON32_PROVIDER_DEFAULT, &Auth->Logon);
        SecureZeroMemory(Data->Password, sizeof(Data->Password));
        if (!Ok)
            return ERROR_LOGON_FAILURE;
    }
    if (!GetTokenInformation(Auth->Logon, TokenElevationType, &Type, sizeof(Type), &Size))
        return ERROR_ACCESS_DENIED;
    if (Type == TokenElevationTypeLimited)
        Auth->Full = GetFullToken(Auth->Logon);
    *Token = Auth->Full ? Auth->Full : Auth->Logon;
    if (!CreateEnvironmentBlock(&Auth->Environment, *Token, FALSE))
        return GetLastError();
    *Environment = Auth->Environment;
    return ERROR_SUCCESS;
}

static DWORD
Dispatch(APPINFO_CLIENT *Client)
{
    AUTHORIZATION Auth = {0};
    WCHAR Name[128], Domain[128], DesktopName[80] = L"WinSta0\\", Expected[64];
    PWSTR DesktopPart = DesktopName + ARRAYSIZE(L"WinSta0\\") - 1;
    DWORD Size = ARRAYSIZE(Name), DomainSize = ARRAYSIZE(Domain), Error = ERROR_ACCESS_DENIED;
    SID_NAME_USE Use;
    static HWINSTA Station;
    HDESK Desktop, Secure;
    DWORD SessionId, CallerSessionId, Returned;

    if (!ProcessIdToSessionId(GetCurrentProcessId(), &SessionId) ||
        !GetTokenInformation(Client->Token, TokenSessionId, &CallerSessionId, sizeof(CallerSessionId), &Returned) ||
        CallerSessionId != SessionId)
        return ERROR_ACCESS_DENIED;
    /* SCM may start the service before Winlogon creates the station. */
    if (!Station)
    {
        HWINSTA Interactive = OpenWindowStationW(L"WinSta0", FALSE, MAXIMUM_ALLOWED);
        if (!Interactive)
            return ERROR_ACCESS_DENIED;
        if (!SetProcessWindowStation(Interactive))
        {
            CloseWindowStation(Interactive);
            return ERROR_ACCESS_DENIED;
        }
        Station = Interactive;
    }
    /* Do not display another logon's elevation request on the active desktop. */
    if (!ImpersonateLoggedOnUser(Client->Token))
        return ERROR_ACCESS_DENIED;
    Desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!RevertToSelf())
        ExitProcess(ERROR_CANNOT_IMPERSONATE);
    if (!Desktop)
        return ERROR_ACCESS_DENIED;

    _swprintf(Expected, L"User-%08lx%08lx", Client->Statistics.AuthenticationId.HighPart,
              Client->Statistics.AuthenticationId.LowPart);
    if (!GetUserObjectInformationW(Desktop, UOI_NAME, DesktopPart,
                                   sizeof(DesktopName) - (DesktopPart - DesktopName) * sizeof(WCHAR), &Returned) ||
        (_wcsicmp(DesktopPart, L"Default") && _wcsicmp(DesktopPart, Expected)))
    {
        CloseDesktop(Desktop);
        return ERROR_ACCESS_DENIED;
    }
    CloseDesktop(Desktop);
    Desktop = OpenDesktopW(DesktopPart, 0, FALSE, MAXIMUM_ALLOWED);
    Secure = OpenDesktopW(L"Winlogon", 0, FALSE, MAXIMUM_ALLOWED);

    if (Desktop && Secure &&
        LookupAccountSidW(NULL, ((PTOKEN_USER)Client->User)->User.Sid, Name, &Size, Domain, &DomainSize, &Use))
    {
        if (Client->Type == TokenElevationTypeLimited)
            Auth.Logon = Client->Token;
        Error = AppInfoLaunch(Client, Secure, Desktop, DesktopName, Name, NULL, Authorize, &Auth);
    }
    if (Auth.Environment)
        DestroyEnvironmentBlock(Auth.Environment);
    if (Auth.Full)
        CloseHandle(Auth.Full);
    if (Auth.Logon && Auth.Logon != Client->Token)
        CloseHandle(Auth.Logon);
    if (Desktop)
        CloseDesktop(Desktop);
    if (Secure)
        CloseDesktop(Secure);
    return Error;
}

static VOID WINAPI
Control(DWORD Code)
{
    if (Code == SERVICE_CONTROL_INTERROGATE)
        SetServiceStatus(StatusHandle, &Status);
}

VOID WINAPI
ServiceMain(DWORD Count, PWSTR *Args)
{
    HANDLE Thread;

    StatusHandle = RegisterServiceCtrlHandlerW(L"Appinfo", Control);
    if (!StatusHandle)
        return;
    if ((Thread = AppInfoListen(Dispatch)))
    {
        Status.dwCurrentState = SERVICE_RUNNING;
        SetServiceStatus(StatusHandle, &Status);
        WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
    }
    Status.dwWin32ExitCode = GetLastError();
    Status.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(StatusHandle, &Status);
}
