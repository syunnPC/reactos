/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Local account and session commands
 */
#include "accounts.h"
#include "cad.h"
#include "../../../base/services/appinfo/policy.h"
#include "../../../base/services/appinfo/client.h"

static BOOL
IsElevatedAdmin(VOID)
{
    TOKEN_ELEVATION Elevation;
    BYTE Sid[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(Sid);
    BOOL Admin;
    HANDLE Token;

    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, Sid, &Size) ||
        !CheckTokenMembership(NULL, Sid, &Admin) || !Admin ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
        return FALSE;
    Admin = GetTokenInformation(Token, TokenElevation, &Elevation, sizeof(Elevation), &Size) &&
            Elevation.TokenIsElevated;
    CloseHandle(Token);
    return Admin;
}

static int
UacCommand(int Count, WCHAR **Args)
{
    DWORD Value;
    HKEY Key;
    LONG Error;

    if (Count == 2 || (Count == 3 && !_wcsicmp(Args[2], L"status")))
        Value = LuaEnabled();
    else if (Count == 3 && (!_wcsicmp(Args[2], L"on") || !_wcsicmp(Args[2], L"off")))
    {
        if (!IsElevatedAdmin())
        {
            wprintf(L"Access denied. Run this command as an elevated administrator.\n");
            return ERROR_ACCESS_DENIED;
        }
        Value = !_wcsicmp(Args[2], L"on");
        Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, LUA_POLICY_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
        if (!Error)
        {
            Error = RegSetValueExW(Key, L"EnableLUA", 0, REG_DWORD, (PBYTE)&Value, sizeof(Value));
            if (!Error)
                Error = RegFlushKey(Key);
            RegCloseKey(Key);
        }
        if (Error)
        {
            wprintf(L"Cannot change UAC policy (error %ld).\n", Error);
            return Error;
        }
        wprintf(L"Sign out and back in for the change to take effect.\n");
    }
    else
    {
        wprintf(L"mwuser uac [on|off|status]\n");
        return 1;
    }
    wprintf(L"User Account Control is %s.\n", Value ? L"on" : L"off");
    return 0;
}

static PCWSTR
SkipArguments(DWORD Count)
{
    PCWSTR Command = GetCommandLineW();
    while (Count--)
    {
        BOOL Quote = FALSE;
        Command += wcsspn(Command, L" \t");
        while (*Command && (Quote || (*Command != L' ' && *Command != L'\t')))
        {
            if (*Command == L'"')
                Quote = !Quote;
            ++Command;
        }
    }
    return Command + wcsspn(Command, L" \t");
}

static int
SasCommand(int Count, WCHAR **Args)
{
    BYTE Sid[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(Sid), Disable;
    BOOL Admin;
    HKEY Key;
    LONG Error;

    if (Count == 2 || (Count == 3 && !_wcsicmp(Args[2], L"status")))
        Disable = IsSasDisabled();
    else if (Count == 3 && (!_wcsicmp(Args[2], L"on") || !_wcsicmp(Args[2], L"off")))
    {
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, Sid, &Size) ||
            !CheckTokenMembership(NULL, Sid, &Admin) || !Admin)
        {
            wprintf(L"Access denied. Only administrators can change the SAS requirement.\n");
            return 1;
        }

        Disable = !_wcsicmp(Args[2], L"off");
        Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, CAD_POLICY_KEY, 0, NULL, 0,
                                KEY_SET_VALUE, NULL, &Key, NULL);
        if (!Error)
        {
            Error = RegSetValueExW(Key, L"DisableCAD", 0, REG_DWORD, (PBYTE)&Disable, sizeof(Disable));
            RegCloseKey(Key);
        }
        if (Error)
        {
            wprintf(L"Cannot change the SAS policy (error %ld).\n", Error);
            return 1;
        }
    }
    else
    {
        wprintf(L"mwuser sas [on|off|status]\n");
        return 1;
    }
    wprintf(L"Ctrl+Alt+Delete is %srequired to log on.\n", Disable ? L"not " : L"");
    return 0;
}

static BOOL
Parse(REQUEST *Message, int Count, WCHAR **Args)
{
    static PCWSTR const Commands[] = {L"list", L"add", L"del", L"passwd", L"runas", L"switch", L"lock", L"logoff"};
    int Password = 0;
    DWORD i;
    PCWSTR Command;

    if (Count < 2)
        return FALSE;
    for (i = 0; i < ARRAYSIZE(Commands); ++i)
        if (!_wcsicmp(Args[1], Commands[i]))
            break;
    if (i == ARRAYSIZE(Commands))
        return FALSE;
    Message->Operation = i;
    if (i == MwList || i >= MwSwitch)
        return Count == 2;
    if (Count < 3 || wcslen(Args[2]) >= ARRAYSIZE(Message->Name))
        return FALSE;
    wcscpy(Message->Name, Args[2]);
    Message->Role = MwUser;
    switch (Message->Operation)
    {
        case MwAdd:
            if (Count > 5)
                return FALSE;
            if (Count >= 4)
            {
                if (!_wcsicmp(Args[3], L"admin"))
                    Message->Role = MwAdmin;
                else if (!_wcsicmp(Args[3], L"guest"))
                    Message->Role = MwGuest;
                else if (_wcsicmp(Args[3], L"user"))
                    return FALSE;
            }
            if (Count == 5)
                Password = 4;
            break;
        case MwDelete:
            return Count == 3;
        case MwPassword:
            if (Count > 4)
                return FALSE;
            if (Count == 4)
                Password = 3;
            break;
        case MwRunAs:
            if (Count < 5)
                return FALSE;
            if (wcscmp(Args[3], L"--"))
            {
                if (Count < 6 || wcscmp(Args[4], L"--"))
                    return FALSE;
                Password = 3;
            }
            /* Preserve the command's original quoting and argument boundaries. */
            Command = SkipArguments(Password ? 5 : 4);
            if (!*Command || wcslen(Command) >= ARRAYSIZE(Message->Command))
                return FALSE;
            wcscpy(Message->Command, Command);
            break;
        default:
            return FALSE;
    }
    if (Password)
    {
        if (wcslen(Args[Password]) >= ARRAYSIZE(Message->Password))
            return FALSE;
        wcscpy(Message->Password, Args[Password]);
        SecureZeroMemory(Args[Password], wcslen(Args[Password]) * sizeof(WCHAR));
    }
    return TRUE;
}

int
wmain(int Count, WCHAR **Args)
{
    static PCWSTR const Roles[] = {L"admin", L"user", L"guest"};
    REQUEST Message = {0};
    RESPONSE Reply;
    HANDLE Pipe;
    DWORD Bytes, Error, i;
    BYTE Buffer[4096];
    if (Count >= 2 && !_wcsicmp(Args[1], L"uac"))
        return UacCommand(Count, Args);
    if (Count >= 3 && !_wcsicmp(Args[1], L"elevate"))
    {
        APPINFO_REQUEST Request = {0};
        HANDLE Process;
        Error = AppInfoResolve(&Request, Args[2], SkipArguments(3), NULL, SW_SHOWNORMAL);
        if (!Error && IsElevatedAdmin())
        {
            STARTUPINFOW Startup = {sizeof(Startup)};
            PROCESS_INFORMATION Child;
            WCHAR Command[MAX_PATH + ARRAYSIZE(Request.Arguments) + 4];
            _swprintf(Command, L"\"%s\" %s", Request.Image, Request.Arguments);
            if (!CreateProcessW(Request.Image, Command, NULL, NULL, FALSE, CREATE_NEW_CONSOLE,
                                NULL, Request.Directory, &Startup, &Child))
                Error = GetLastError();
            else
            {
                Process = Child.hProcess;
                CloseHandle(Child.hThread);
            }
        }
        else if (!Error)
            Error = AppInfoElevate(&Request, &Process);
        if (!Error)
            CloseHandle(Process);
        else
            wprintf(L"Elevation failed (error %lu).\n", Error);
        return Error;
    }
    if (Count >= 2 && !_wcsicmp(Args[1], L"sas"))
        return SasCommand(Count, Args);
    if (!Parse(&Message, Count, Args))
    {
        wprintf(L"mwuser list | switch | lock | logoff\n"
                L"mwuser elevate <command...>\n"
                L"mwuser uac [on|off|status]\n"
                L"mwuser sas [on|off|status]\n"
                L"mwuser add <name> [admin|user|guest] [password]\n"
                L"mwuser del <name>\n"
                L"mwuser passwd <name> [newpass]\n"
                L"mwuser runas <name> [password] -- <command...>\n");
        return 1;
    }
    Pipe = CreateFileW(MW_PIPE, GENERIC_READ | FILE_WRITE_DATA, 0, NULL, OPEN_EXISTING,
                       SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, NULL);
    if (Pipe == INVALID_HANDLE_VALUE || !WriteFile(Pipe, &Message, sizeof(Message), &Bytes, NULL) ||
        Bytes != sizeof(Message))
    {
        Error = GetLastError();
        SecureZeroMemory(&Message, sizeof(Message));
        wprintf(L"Cannot contact the logon service (error %lu).\n", Error);
        return 1;
    }
    SecureZeroMemory(&Message, sizeof(Message));
    if (!ReadFile(Pipe, &Reply, sizeof(Reply), &Bytes, NULL) || Bytes != sizeof(Reply))
        return 1;
    if (Reply.Error == ERROR_LOGON_FAILURE)
        wprintf(L"The user name or password is incorrect.\n");
    else if (Reply.Error == ERROR_ACCESS_DENIED)
        wprintf(L"Access denied.\n");
    else if (Reply.Error == ERROR_BUSY)
        wprintf(L"The user is signed in.\n");
    else if (Reply.Error)
        wprintf(L"Operation failed (error %lu).\n", Reply.Error);
    else if (Reply.Count)
    {
        wprintf(L"Account                 RID      Role     UID      Status\n");
        for (i = 0; i < Reply.Count && i < MW_MAX_ACCOUNTS; ++i)
        {
            ACCOUNT *Account = &Reply.Accounts[i];
            if (Account->Role <= MwGuest)
                wprintf(L"%-23.32s %-8lu %-8s %-8lu %s\n", Account->Name, Account->Rid, Roles[Account->Role],
                        Account->UnixId, Account->Active ? L"Signed in" : L"");
        }
    }
    else
    {
        while (ReadFile(Pipe, Buffer, sizeof(Buffer), &Bytes, NULL) && Bytes)
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), Buffer, Bytes, &Bytes, NULL);
    }
    CloseHandle(Pipe);
    return Reply.Error != ERROR_SUCCESS;
}
