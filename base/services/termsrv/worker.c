/* SPDX-License-Identifier: GPL-2.0-or-later
 * The session worker is launched by SMSS in the new MM session.
 */
#include "termsrv.h"
#include <undocuser.h>
#include <userenv.h>
#include <ntsecapi.h>
#include <ntstatus.h>
#include "resource.h"

/* Share the MinWin account implementation, without creating a second SRM listener. */
#include "accounts.c"

BOOL WINAPI SetWindowStationUser(HWINSTA, PLUID, PSID, DWORD);
BOOL WINAPI LockWindowStation(HWINSTA);
VOID ShowCredentials(VOID);

static SESSION Desktop;
static PROFILEINFOW Profile;
static BYTE TokenUserBuffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
static HWINSTA Station;
static HANDLE Control, BeginLogon, ClipRead, ClipWrite;
static volatile LONG PendingRid, ShellPid;
static DWORD Width, Height;

BOOL Transfer(HANDLE Pipe, void *Data, DWORD Size, BOOL Write)
{
    BYTE *ptr = Data;
    DWORD done;
    while (Size)
    {
        if (!(Write ? WriteFile(Pipe, ptr, Size, &done, NULL) : ReadFile(Pipe, ptr, Size, &done, NULL)) || !done)
            return FALSE;
        ptr += done;
        Size -= done;
    }
    return TRUE;
}

BOOL
OpenAccounts(HANDLE MonitorPort)
{
    DWORD type, size = sizeof(Machine);
    BOOLEAN old;
    Monitor = MonitorPort;
    if (!Monitor)
        return NT_SUCCESS(RtlAdjustPrivilege(SE_ASSIGNPRIMARYTOKEN_PRIVILEGE, TRUE, FALSE, &old)) &&
               NT_SUCCESS(RtlAdjustPrivilege(SE_INCREASE_QUOTA_PRIVILEGE, TRUE, FALSE, &old)) &&
               NT_SUCCESS(RtlAdjustPrivilege(SE_TCB_PRIVILEGE, TRUE, FALSE, &old));
    return NT_SUCCESS(RtlAdjustPrivilege(SE_CREATE_TOKEN_PRIVILEGE, TRUE, FALSE, &old)) &&
           NT_SUCCESS(RtlAdjustPrivilege(SE_ASSIGNPRIMARYTOKEN_PRIVILEGE, TRUE, FALSE, &old)) &&
           NT_SUCCESS(RtlAdjustPrivilege(SE_INCREASE_QUOTA_PRIVILEGE, TRUE, FALSE, &old)) &&
           NT_SUCCESS(RtlAdjustPrivilege(SE_TCB_PRIVILEGE, TRUE, FALSE, &old)) &&
           InitializeStandaloneProfiles() &&
           NT_SUCCESS(BCryptOpenAlgorithmProvider(&Sha256, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)) &&
           !RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ReactOS\\MinWin\\Accounts", 0, KEY_READ, &Accounts) &&
           !RegQueryValueExW(Accounts, L"@Machine", NULL, &type, (PBYTE)Machine, &size) &&
           type == REG_BINARY && size == sizeof(Machine);
}

BOOL IsSignedIn(DWORD Rid)
{
    return ShellPid && Desktop.Account.Rid == Rid;
}

static HANDLE
Launch(PCWSTR Program, HANDLE Input, HANDLE Output, DWORD *Pid)
{
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    WCHAR command[MAX_PATH];
    DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | CREATE_NO_WINDOW;

    if (ExpandEnvironmentStringsW(Program, command, ARRAYSIZE(command)) > ARRAYSIZE(command))
        return NULL;
    si.lpDesktop = Desktop.DesktopName;
    if (Input)
    {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = Input;
        si.hStdOutput = si.hStdError = Output;
    }
    if (!CreateProcessAsUserW(Desktop.Token, NULL, command, NULL, NULL, Input != NULL, flags,
                              Desktop.Environment, Desktop.Profile, &si, &pi))
        return NULL;
    if (!AssignProcessToJobObject(Desktop.Job, pi.hProcess) || ResumeThread(pi.hThread) == (DWORD)-1)
    {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        pi.hProcess = NULL;
    }
    if (Pid && pi.hProcess)
        *Pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

/* The clipboard is keyed by the process authentication LUID. Run this end
 * inside the logged-on user's job, with only private anonymous pipe handles. */
static void
StartClipboard(void)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE input = NULL, output = NULL, process;
    if (CreatePipe(&input, &ClipWrite, &sa, TS_CLIP_LIMIT) &&
        CreatePipe(&ClipRead, &output, &sa, TS_CLIP_LIMIT) &&
        SetHandleInformation(ClipWrite, HANDLE_FLAG_INHERIT, 0) &&
        SetHandleInformation(ClipRead, HANDLE_FLAG_INHERIT, 0))
    {
        process = Launch(L"%SystemRoot%\\system32\\termsrv.exe --clipboard", input, output, NULL);
        if (process) CloseHandle(process);
    }
    if (input) CloseHandle(input);
    if (output) CloseHandle(output);
}

static BOOL
HasRemoteLogonRight(HANDLE Token, PSID Sid)
{
    static const WCHAR *Rights[] =
    {
        SE_DENY_REMOTE_INTERACTIVE_LOGON_NAME,
        SE_REMOTE_INTERACTIVE_LOGON_NAME
    };
    LSA_OBJECT_ATTRIBUTES Attributes = {0};
    PLSA_ENUMERATION_INFORMATION Accounts;
    LSA_UNICODE_STRING Right;
    LSA_HANDLE Policy;
    PTOKEN_GROUPS Groups;
    TOKEN_ELEVATION_TYPE Type;
    NTSTATUS Status;
    DWORD Size, i, j, k, Count;
    BOOL Allowed = FALSE;

    if (!GetTokenInformation(Token, TokenElevationType, &Type, sizeof(Type), &Size))
        return FALSE;

    GetTokenInformation(Token, TokenGroups, NULL, 0, &Size);
    Groups = LocalAlloc(LPTR, Size);
    if (!Groups)
        return FALSE;
    if (!GetTokenInformation(Token, TokenGroups, Groups, Size, &Size) ||
        !NT_SUCCESS(LsaOpenPolicy(NULL, &Attributes, POLICY_LOOKUP_NAMES | POLICY_VIEW_LOCAL_INFORMATION,
                                  &Policy)))
    {
        LocalFree(Groups);
        return FALSE;
    }

    for (i = 0; i < ARRAYSIZE(Rights); ++i)
    {
        BOOL Match = FALSE;

        RtlInitUnicodeString(&Right, Rights[i]);
        Status = LsaEnumerateAccountsWithUserRight(Policy, &Right, (PVOID *)&Accounts, &Count);
        if (Status == STATUS_NO_MORE_ENTRIES)
            continue;
        if (!NT_SUCCESS(Status))
            break;

        for (j = 0; !Match && j < Count; ++j)
        {
            Match = EqualSid(Accounts[j].Sid, Sid);
            for (k = 0; !Match && k < Groups->GroupCount; ++k)
            {
                PSID_AND_ATTRIBUTES Group = &Groups->Groups[k];

                if (!EqualSid(Accounts[j].Sid, Group->Sid))
                    continue;
                /* Evaluate logon rights before UAC filters the administrator SID. */
                Match = (Group->Attributes & SE_GROUP_ENABLED) ||
                        ((Group->Attributes & SE_GROUP_USE_FOR_DENY_ONLY) &&
                         (i == 0 || (Type == TokenElevationTypeLimited &&
                                     IsWellKnownSid(Group->Sid, WinBuiltinAdministratorsSid))));
            }
        }
        LsaFreeMemory(Accounts);
        if (Match)
        {
            Allowed = (i != 0);
            break;
        }
    }
    LsaClose(Policy);
    LocalFree(Groups);
    return Allowed;
}

static BOOL
LogonAccount(PCWSTR Name, PCWSTR Password, ACCOUNT *Account)
{
    TOKEN_STATISTICS Statistics;
    DWORD Size;
    PSID Sid;

    if (Monitor)
        return Authenticate(Name, Password, Account) == ERROR_SUCCESS;

    if (!LogonUserW((PWSTR)Name, L".", (PWSTR)Password, LOGON32_LOGON_INTERACTIVE,
                    LOGON32_PROVIDER_DEFAULT, &Desktop.Token))
        return FALSE;

    if (GetTokenInformation(Desktop.Token, TokenUser, TokenUserBuffer, sizeof(TokenUserBuffer), &Size) &&
        GetTokenInformation(Desktop.Token, TokenStatistics, &Statistics, sizeof(Statistics), &Size))
    {
        Sid = ((PTOKEN_USER)TokenUserBuffer)->User.Sid;
        if (IsValidSid(Sid) && *GetSidSubAuthorityCount(Sid) == 5 &&
            *GetSidSubAuthority(Sid, 0) == SECURITY_NT_NON_UNIQUE &&
            *GetSidSubAuthority(Sid, 4) != DOMAIN_USER_RID_GUEST &&
            HasRemoteLogonRight(Desktop.Token, Sid) &&
            AccountName(Sid, Account->Name))
        {
            Account->Rid = *GetSidSubAuthority(Sid, 4);
            Desktop.Logon = Statistics.AuthenticationId;
            Desktop.Sid = Sid;
            return TRUE;
        }
    }
    CloseHandle(Desktop.Token);
    Desktop.Token = NULL;
    return FALSE;
}

static BOOL
LoadDesktopProfile(VOID)
{
    DWORD Size = ARRAYSIZE(Desktop.Profile);
    if (Monitor)
        return PrepareProfile(&Desktop);

    Profile.dwSize = sizeof(Profile);
    Profile.dwFlags = PI_NOUI;
    Profile.lpUserName = Desktop.Account.Name;
    return LoadUserProfileW(Desktop.Token, &Profile) &&
           GetUserProfileDirectoryW(Desktop.Token, Desktop.Profile, &Size) &&
           CreateEnvironmentBlock((PVOID *)&Desktop.Environment, Desktop.Token, FALSE);
}

DWORD SignIn(PCWSTR Name, PCWSTR Password)
{
    ACCOUNT account = {0};
    SECURITY security;
    DWORD pid, id = NtCurrentPeb()->SessionId;
    if (ShellPid || !Password[0] || !LogonAccount(Name, Password, &account))
    {
        Sleep(500);
        return ERROR_LOGON_FAILURE;
    }
    /* Only the verified account RID is sent to the broker for reconnect. */
    Desktop.Account = account;
    InterlockedExchange(&PendingRid, account.Rid);
    if (WaitForSingleObject(BeginLogon, 30000) != WAIT_OBJECT_0)
        ExitProcess(ERROR_TIMEOUT);
    if (Monitor && !CreateLogonToken(&Desktop))
    {
        DbgPrint("termsrv: token creation failed %lu\n", GetLastError());
        ExitProcess(ERROR_LOGON_FAILURE);
    }
    if (!SetTokenInformation(Desktop.Token, TokenSessionId, &id, sizeof(id)))
    {
        DbgPrint("termsrv: token session assignment failed %lu\n", GetLastError());
        ExitProcess(ERROR_LOGON_FAILURE);
    }
    if (!LoadDesktopProfile() || !SecurityFor(&security, Desktop.Sid, GENERIC_ALL, 0))
    {
        DbgPrint("termsrv: profile setup failed %lu\n", GetLastError());
        ExitProcess(ERROR_LOGON_FAILURE);
    }

    wcscpy(Desktop.DesktopName, L"WinSta0\\Default");
    Desktop.Desktop = CreateDesktopW(L"Default", NULL, NULL, 0, MAXIMUM_ALLOWED, &security.Attributes);
    Desktop.Job = CreateJobObjectW(NULL, NULL);
    if (!Desktop.Desktop || !Desktop.Job ||
        !SetWindowStationUser(Station, &Desktop.Logon, Desktop.Sid, GetLengthSid(Desktop.Sid)) ||
        !SwitchDesktop(Desktop.Desktop))
    {
        DbgPrint("termsrv: desktop activation failed %lu\n", GetLastError());
        ExitProcess(ERROR_ACCESS_DENIED);
    }
    Desktop.Shell[1] = Launch(L"%SystemRoot%\\explorer.exe", NULL, NULL, &pid);
    if (!Desktop.Shell[1])
    {
        DbgPrint("termsrv: shell launch failed %lu\n", GetLastError());
        ExitProcess(ERROR_PROCESS_ABORTED);
    }
    StartClipboard();
    InterlockedExchange(&ShellPid, pid);
    return ERROR_SUCCESS;
}

static void
Inject(const SESSION_REQUEST *r)
{
    INPUT in = {0};
    if (r->Type == TS_MOUSE)
    {
        DWORD f = r->Flags;
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
        in.mi.dx = (min(r->X, Width - 1) * 65536 + 32768) / Width;
        in.mi.dy = (min(r->Y, Height - 1) * 65536 + 32768) / Height;
        if (f & 0x1000) in.mi.dwFlags |= (f & 0x8000) ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        if (f & 0x2000) in.mi.dwFlags |= (f & 0x8000) ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        if (f & 0x4000) in.mi.dwFlags |= (f & 0x8000) ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        if (f & 0x200)
        {
            in.mi.dwFlags |= MOUSEEVENTF_WHEEL;
            in.mi.mouseData = (f & 0xff) - (f & 0x100);
        }
    }
    else
    {
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = (WORD)r->X;
        in.ki.dwFlags = r->Type == TS_UNICODE ? KEYEVENTF_UNICODE : KEYEVENTF_SCANCODE;
        if (r->Flags & 0x8000) in.ki.dwFlags |= KEYEVENTF_KEYUP;
        if (r->Flags & 0x100) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    SendInput(1, &in, sizeof(in));
}

int ClipboardWorker(void)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD size, sequence = 0;
    BYTE *data = LocalAlloc(LPTR, TS_CLIP_LIMIT);
    HWND owner = CreateWindowW(L"STATIC", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (!owner || !data) return 1;
    for (;;)
    {
        MSG message;
        DWORD available;
        HGLOBAL memory;
        void *ptr;

        /* EmptyClipboard sends WM_DESTROYCLIPBOARD synchronously to the
         * previous owner. Keep dispatching while waiting for the next poll. */
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        if (!PeekNamedPipe(input, NULL, 0, NULL, &available, NULL))
            break;
        if (available < sizeof(size))
        {
            MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
            continue;
        }
        if (!Transfer(input, &size, sizeof(size), FALSE))
            break;
        if (size)
        {
            if (size > TS_CLIP_LIMIT || (size & 1) || !Transfer(input, data, size, FALSE))
                break;
            if (!OpenClipboard(owner))
                continue;
            memory = GlobalAlloc(GMEM_MOVEABLE, size);
            if (memory && (ptr = GlobalLock(memory)))
            {
                memcpy(ptr, data, size);
                GlobalUnlock(memory);
                if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory))
                    memory = NULL;
            }
            if (memory) GlobalFree(memory);
            CloseClipboard();
            sequence = GetClipboardSequenceNumber();
            continue;
        }
        if (sequence != GetClipboardSequenceNumber() && OpenClipboard(owner))
        {
            sequence = GetClipboardSequenceNumber();
            memory = GetClipboardData(CF_UNICODETEXT);
            if (memory && (ptr = GlobalLock(memory)))
            {
                DWORD limit = min(GlobalSize(memory), TS_CLIP_LIMIT) / sizeof(WCHAR), i;
                for (i = 0; i < limit && ((WCHAR *)ptr)[i]; ++i) {}
                if (i < limit)
                {
                    size = (i + 1) * sizeof(WCHAR);
                    memcpy(data, ptr, size);
                }
                GlobalUnlock(memory);
            }
            CloseClipboard();
        }
        if (!Transfer(output, &size, sizeof(size), TRUE) || !Transfer(output, data, size, TRUE))
            break;
    }
    LocalFree(data);
    return 0;
}

static DWORD WINAPI
ServeDesktop(void *Context)
{
    SESSION_REQUEST request;
    SESSION_UPDATE update;
    BYTE *text = LocalAlloc(LPTR, TS_CLIP_LIMIT);
    DWORD lastCheck = 0;
    HDESK active = NULL;
    LONG loggedOn = 0;
    POINT mouse;

    if (!text) ExitProcess(ERROR_NOT_ENOUGH_MEMORY);
    while (Transfer(Control, &request, sizeof(request), FALSE))
    {
        if (request.Command == SessionEnd) break;
        if (!active || (!loggedOn && ShellPid))
        {
            HDESK next = OpenInputDesktop(0, FALSE, MAXIMUM_ALLOWED);
            if (next && SetThreadDesktop(next))
            {
                if (active) CloseDesktop(active);
                active = next;
                loggedOn = ShellPid;
            }
            else if (next) CloseDesktop(next);
        }
        if (request.Command == SessionStart)
            SetEvent(BeginLogon);
        else if (request.Command == SessionInput)
            Inject(&request);
        else if (request.Command == SessionRefresh)
            ExtEscape(NULL, RDP_INVALIDATE, 0, NULL, 0, NULL);
        else if (request.Command == SessionClipboard)
        {
            if (request.Size > TS_CLIP_LIMIT || !Transfer(Control, text, request.Size, FALSE))
                break;
            if (loggedOn && ClipWrite && Transfer(ClipWrite, &request.Size, sizeof(DWORD), TRUE))
                Transfer(ClipWrite, text, request.Size, TRUE);
        }
        else if (request.Command == SessionPoll)
        {
            ZeroMemory(&update, sizeof(update));
            update.Rid = PendingRid;
            if (update.Rid)
                wcscpy(update.User, Desktop.Account.Name);
            if (loggedOn)
            {
                update.ShellPid = loggedOn;
                update.Logon = Desktop.Logon;
                if (WaitForSingleObject(Desktop.Shell[1], 0) == WAIT_OBJECT_0)
                    break;
                if (ClipRead && GetTickCount() - lastCheck >= 200)
                {
                    DWORD size = 0;
                    lastCheck = GetTickCount();
                    if (Transfer(ClipWrite, &size, sizeof(size), TRUE) &&
                        Transfer(ClipRead, &size, sizeof(size), FALSE) && size <= TS_CLIP_LIMIT &&
                        Transfer(ClipRead, text, size, FALSE))
                        update.ClipboardBytes = size;
                }
            }
            if (GetCursorPos(&mouse))
            {
                update.MouseX = mouse.x;
                update.MouseY = mouse.y;
            }
            if (ExtEscape(NULL, RDP_READ_TILE, 0, NULL, sizeof(update.Tile), (LPSTR)&update.Tile) <= 0)
                update.Tile.Width = 0;
            if (!Transfer(Control, &update, sizeof(update), TRUE) ||
                !Transfer(Control, text, update.ClipboardBytes, TRUE))
                break;
        }
    }
    if (Profile.hProfile)
    {
        if (Desktop.Job)
            TerminateJobObject(Desktop.Job, 0);
        UnloadUserProfile(Desktop.Token, Profile.hProfile);
    }
    ExitProcess(0);
    return 0;
}

int SessionWorker(PCWSTR PipeName)
{
    SECURITY security;
    SID interactive = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_INTERACTIVE_RID}};
    SESSION_REQUEST init;
    DEVMODEW mode = {0};
    HDESK logon;
    HDC dc;
    HWND dialog;
    MSG msg;
    HANDLE thread;

    if (!NtCurrentPeb()->SessionId || wcsncmp(PipeName, TS_PIPE_PREFIX, ARRAYSIZE(TS_PIPE_PREFIX) - 1))
        return ERROR_ACCESS_DENIED;
    Control = CreateFileW(PipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                          SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (Control == INVALID_HANDLE_VALUE || !Transfer(Control, &init, sizeof(init), FALSE) ||
        init.Command != SessionInit || !OpenAccounts((HANDLE)init.Monitor) ||
        !RegisterLogonProcess(GetCurrentProcessId(), TRUE))
        return ERROR_INVALID_HANDLE;
    BeginLogon = CreateEventW(NULL, FALSE, FALSE, NULL);
    mode.dmSize = sizeof(mode);
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    mode.dmPelsWidth = Width = init.X;
    mode.dmPelsHeight = Height = init.Y;
    if (!BeginLogon || ChangeDisplaySettingsW(&mode, 0) != DISP_CHANGE_SUCCESSFUL ||
        !SecurityFor(&security, &interactive, WINSTA_ENUMDESKTOPS | WINSTA_READATTRIBUTES |
                     WINSTA_ACCESSCLIPBOARD | WINSTA_ACCESSGLOBALATOMS | WINSTA_ENUMERATE |
                     WINSTA_READSCREEN | WINSTA_WRITEATTRIBUTES | READ_CONTROL, 0))
        return ERROR_INVALID_PARAMETER;
    Station = CreateWindowStationW(L"WinSta0", 0, MAXIMUM_ALLOWED, &security.Attributes);
    if (!Station || !SetProcessWindowStation(Station) || !SecurityFor(&security, NULL, 0, 0))
        return ERROR_ACCESS_DENIED;
    logon = CreateDesktopW(L"Winlogon", NULL, NULL, 0, MAXIMUM_ALLOWED, &security.Attributes);
    if (!logon || !SetThreadDesktop(logon) || !SwitchDesktop(logon) || !LockWindowStation(Station))
        return ERROR_ACCESS_DENIED;
    dc = GetDC(NULL);
    if (!dc) return ERROR_INVALID_HANDLE;
    PaintDesktop(dc);
    ReleaseDC(NULL, dc);
    UpdatePerUserSystemParameters(0, TRUE);
    dialog = InitializeLogon();
    if (!dialog) return ERROR_INVALID_WINDOW_HANDLE;
    EnableWindow(GetDlgItem(dialog, IDC_LOGON_SHUTDOWN), FALSE);
    ShowCredentials();
    thread = CreateThread(NULL, 0, ServeDesktop, NULL, 0, NULL);
    if (!thread) return GetLastError();
    CloseHandle(thread);
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        if (!IsDialogMessageW(dialog, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}

BOOL AccountName(PSID Sid, PWSTR Name)
{
    WCHAR expected[96];
    RESPONSE accounts;
    PSID candidate;
    DWORD i;
    if (!Monitor)
    {
        WCHAR domain[64];
        DWORD domainSize = ARRAYSIZE(domain), nameSize = ARRAYSIZE(Desktop.Account.Name);
        SID_NAME_USE use;

        return LookupAccountSidW(NULL, Sid, Name, &nameSize, domain, &domainSize, &use) &&
               use == SidTypeUser;
    }
    if (ListAccounts(&accounts)) return FALSE;
    for (i = 0; i < accounts.Count; ++i)
    {
        SidString(accounts.Accounts[i].Rid, expected);
        if (ConvertStringSidToSidW(expected, &candidate))
        {
            BOOL matches = EqualSid(Sid, candidate);
            LocalFree(candidate);
            if (matches)
            {
                wcscpy(Name, accounts.Accounts[i].Name);
                return TRUE;
            }
        }
    }
    return FALSE;
}
