/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interactive logon and desktop session controller
 */
#include "accounts.h"
#include "../../../base/services/appinfo/broker.h"
#include "resource.h"
#include <undocuser.h>
#include <reactos/libs/ntcon.h>
#include <reactos/subsys/sm/smmsg.h>

BOOL WINAPI SetWindowStationUser(HWINSTA, PLUID, PSID, DWORD);
BOOL WINAPI LockWindowStation(HWINSTA);

VOID ShowCredentials(VOID);
INT_PTR ShowSecurity(PCWSTR Name, BOOL CanSwitch);

#define SAS_HOTKEY 1
static BOOL SingleSession, SurfaceManager;
static HWINSTA Station;
static HDESK Winlogon;
static SESSION Sessions[MW_MAX_ACCOUNTS], *Current;
static HANDLE Serial;

/* Keep session control available while a runas client drains its output.
 * Only the desktop thread changes accounts, jobs or the session table. */
typedef struct
{
    HANDLE Pipe, Pending, Completed, Output;
    REQUEST Request;
    RESPONSE Response;
    TOKEN_STATISTICS Caller;
    BYTE Identity[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    BOOL Administrator;
    SESSION Command;
} CLIENT;

#define CONTROL_SLOTS 4
static CLIENT Clients[CONTROL_SLOTS];
static HANDLE Pending[CONTROL_SLOTS + 1], ElevationDone;
static APPINFO_CLIENT *Elevation;
static DWORD Commands;

typedef struct _RETIRED_LOGON
{
    struct _RETIRED_LOGON *Next;
    LUID Logon;
    DWORD Due, Delay;
} RETIRED_LOGON;

static RETIRED_LOGON *Retired;

static BOOL
InitializeDesktop(VOID)
{
    SECURITY Security;
    SID Interactive = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_INTERACTIVE_RID}};
    HDC Screen;

    if (!RegisterLogonProcess(GetCurrentProcessId(), TRUE) ||
        !SecurityFor(&Security, &Interactive, WINSTA_ENUMDESKTOPS | WINSTA_READATTRIBUTES |
                      WINSTA_ACCESSCLIPBOARD | WINSTA_ACCESSGLOBALATOMS | WINSTA_ENUMERATE |
                      WINSTA_READSCREEN | WINSTA_WRITEATTRIBUTES | READ_CONTROL, 0))
        return FALSE;
    Station = CreateWindowStationW(L"WinSta0", 0, MAXIMUM_ALLOWED, &Security.Attributes);
    if (!Station || !SetProcessWindowStation(Station) || !SecurityFor(&Security, NULL, 0, 0))
        return FALSE;
    Winlogon = CreateDesktopW(L"Winlogon", NULL, NULL, 0, MAXIMUM_ALLOWED, &Security.Attributes);
    if (!Winlogon || !SetThreadDesktop(Winlogon) || !SwitchDesktop(Winlogon) || !LockWindowStation(Station))
        return FALSE;
    Screen = GetDC(NULL);
    if (!Screen)
        return FALSE;
    PaintDesktop(Screen);
    ReleaseDC(NULL, Screen);
    return UpdatePerUserSystemParameters(0, TRUE);
}

static VOID
StartDhcp(VOID)
{
    WCHAR Command[MAX_PATH];
    STARTUPINFOW Startup = {sizeof(Startup)};
    PROCESS_INFORMATION Process;

    ExpandEnvironmentStringsW(L"%SystemRoot%\\System32\\mwdhcp.exe", Command, ARRAYSIZE(Command));
    if (GetFileAttributesW(Command) == INVALID_FILE_ATTRIBUTES)
        return;
    Startup.lpDesktop = L"WinSta0\\Winlogon";
    if (CreateProcessW(Command, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &Startup, &Process))
    {
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
    }
}

static VOID
StartTermSrv(VOID)
{
    WCHAR Path[MAX_PATH], Command[MAX_PATH + 32];
    STARTUPINFOW Startup = {sizeof(Startup)};
    PROCESS_INFORMATION Process;
    HANDLE Port, Inherited = NULL;

    if (NtCurrentPeb()->SessionId != 0)
        return;
    Port = GetMonitorPort();
    if (!Port)
        return;
    ExpandEnvironmentStringsW(L"%SystemRoot%\\System32\\termsrv.exe", Path, ARRAYSIZE(Path));
    if (GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES)
        return;
    if (!DuplicateHandle(GetCurrentProcess(), Port, GetCurrentProcess(), &Inherited,
                         0, TRUE, DUPLICATE_SAME_ACCESS))
        return;
    _snwprintf(Command, ARRAYSIZE(Command), L"\"%ls\" --srm-port %lx",
               Path, (ULONG)(ULONG_PTR)Inherited);
    Command[ARRAYSIZE(Command) - 1] = L'\0';
    Startup.lpDesktop = L"WinSta0\\Winlogon";
    if (CreateProcessW(Path, Command, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &Startup, &Process))
    {
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
    }
    CloseHandle(Inherited);
}

static VOID
CheckSerial(VOID)
{
    UNICODE_STRING Image = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\ntsh.exe");
    UNICODE_STRING Command = RTL_CONSTANT_STRING(L"ntsh.exe /i");
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    NTSTATUS Status;

    if (Serial)
    {
        if (WaitForSingleObject(Serial, 0) != WAIT_OBJECT_0)
            return;
        CloseHandle(Serial);
        Serial = NULL;
    }
    Status = RtlCreateProcessParameters(&Parameters, &Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return;
    Parameters->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
    Process.Size = sizeof(Process);
    Status = RtlCreateUserProcess(&Image, OBJ_CASE_INSENSITIVE, Parameters, NULL, NULL, NULL, FALSE,
                                  NULL, NULL, &Process);
    RtlDestroyProcessParameters(Parameters);
    if (!NT_SUCCESS(Status))
        return;
    if (NT_SUCCESS(SmResumeUserProcess(&Process)))
        Serial = Process.ProcessHandle;
    else
        NtClose(Process.ProcessHandle);
}

static SESSION *
FindSession(DWORD Rid)
{
    DWORD i;
    for (i = 0; i < ARRAYSIZE(Sessions); ++i)
        if (Sessions[i].Account.Rid == Rid)
            return &Sessions[i];
    return NULL;
}

BOOL
IsSignedIn(DWORD Rid)
{
    DWORD i;
    for (i = 0; i < ARRAYSIZE(Clients); ++i)
        if (Clients[i].Command.Account.Rid == Rid)
            return TRUE;
    return FindSession(Rid) != NULL;
}

/* The pipe client and exiting processes may still hold token references. */
static VOID
ReapLogons(VOID)
{
    RETIRED_LOGON **Link = &Retired, *Entry;
    DWORD Now = GetTickCount();
    NTSTATUS Status;

    while ((Entry = *Link))
    {
        if ((LONG)(Now - Entry->Due) >= 0)
        {
            Status = DeleteLogon(&Entry->Logon);
            if (Status != STATUS_BAD_LOGON_SESSION_STATE)
            {
                if (!NT_SUCCESS(Status))
                    DbgPrint("mwdesk: logon cleanup failed %08lx\n", Status);
                *Link = Entry->Next;
                LocalFree(Entry);
                continue;
            }
            Entry->Delay = min(Entry->Delay * 2, 60000);
            Entry->Due = Now + Entry->Delay;
        }
        Link = &Entry->Next;
    }
}

static VOID
EndSession(SESSION *Session)
{
    DWORD i;
    if (Session->Job)
    {
        TerminateJobObject(Session->Job, 0);
        CloseHandle(Session->Job);
    }
    for (i = 0; i < ARRAYSIZE(Session->Shell); ++i)
    {
        if (Session->Shell[i])
        {
            WaitForSingleObject(Session->Shell[i], 2000);
            CloseHandle(Session->Shell[i]);
        }
    }
    if (Session->Desktop)
        CloseDesktop(Session->Desktop);
    if (Session->Environment)
        RtlDestroyEnvironment(Session->Environment);
    if (Session->FullToken)
        CloseHandle(Session->FullToken);
    if (Session->Token)
    {
        RETIRED_LOGON *Entry = LocalAlloc(LMEM_FIXED, sizeof(*Entry));
        CloseHandle(Session->Token);
        if (Entry)
        {
            Entry->Logon = Session->Logon;
            Entry->Delay = 500;
            Entry->Due = GetTickCount() + Entry->Delay;
            Entry->Next = Retired;
            Retired = Entry;
        }
        else
            DeleteLogon(&Session->Logon);
    }
    LocalFree(Session->Sid);
    ZeroMemory(Session, sizeof(*Session));
}

static BOOL
NewSession(SESSION *Session, ACCOUNT *Account)
{
    SECURITY Security;
    BYTE Administrators[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(Administrators);
    Session->Account = *Account;
    if (!CreateLogonToken(Session))
    {
        DbgPrint("mwdesk: token failed %lu\n", GetLastError());
        return FALSE;
    }
    if (!PrepareProfile(Session) ||
        !SecurityFor(&Security, Session->Sid, GENERIC_ALL, 0) ||
        !CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, Administrators, &Size) ||
        !AddAccessAllowedAce((PACL)Security.Acl, ACL_REVISION, GENERIC_ALL, Administrators))
        return FALSE;

    _swprintf(Session->DesktopName, L"WinSta0\\User_%lu_%08lx", Account->Rid, Session->Logon.LowPart);
    Session->Desktop = CreateDesktopW(wcschr(Session->DesktopName, L'\\') + 1, NULL, NULL, 0,
                                      MAXIMUM_ALLOWED, &Security.Attributes);
    Session->Job = CreateJobObjectW(NULL, NULL);
    return Session->Desktop && Session->Job;
}

static HANDLE
Launch(SESSION *Session, PWSTR Command, HANDLE Redirect)
{
    STARTUPINFOW Startup = {sizeof(Startup)};
    PROCESS_INFORMATION Process;
    DWORD Flags = CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED;

    Startup.lpDesktop = Session->DesktopName;
    if (Redirect)
    {
        Startup.dwFlags = STARTF_USESTDHANDLES;
        Startup.hStdOutput = Startup.hStdError = Redirect;
        Flags |= DETACHED_PROCESS;
    }
    if (!CreateProcessAsUserW(Session->Token, NULL, Command, NULL, NULL, Redirect != NULL, Flags,
                               Session->Environment, Session->Profile, &Startup, &Process))
    {
        DbgPrint("mwdesk: CreateProcessAsUser failed %lu\n", GetLastError());
        return NULL;
    }
    if (!AssignProcessToJobObject(Session->Job, Process.hProcess) || ResumeThread(Process.hThread) == (DWORD)-1)
    {
        DbgPrint("mwdesk: cannot start job process %lu\n", GetLastError());
        TerminateProcess(Process.hProcess, 1);
        CloseHandle(Process.hProcess);
        Process.hProcess = NULL;
    }
    CloseHandle(Process.hThread);
    return Process.hProcess;
}

static BOOL
CheckShell(SESSION *Session)
{
    DWORD i, Now = GetTickCount();
    WCHAR Command[MAX_PATH];
    for (i = SurfaceManager ? 0 : 1; i < ARRAYSIZE(Session->Shell); ++i)
    {
        if (Session->Shell[i])
        {
            if (WaitForSingleObject(Session->Shell[i], 0) != WAIT_OBJECT_0)
                continue;
            CloseHandle(Session->Shell[i]);
            Session->Shell[i] = NULL;
        }
        if (Session->Restart[i] && (LONG)(Now - Session->Restart[i]) < 0)
            continue;
        ExpandEnvironmentStringsW(i ? L"%SystemRoot%\\explorer.exe" : L"%SystemRoot%\\system32\\mwsurf.exe",
                                  Command, ARRAYSIZE(Command));
        Session->Shell[i] = Launch(Session, Command, NULL);
        Session->Restart[i] = Now + 3000;
    }
    return (!SurfaceManager || Session->Shell[0]) && Session->Shell[1];
}

DWORD
SignIn(PCWSTR Name, PCWSTR Password)
{
    SESSION *Session;
    ACCOUNT Account;
    DWORD Error = Authenticate(Name, Password, &Account);
    BOOL New;
    if (Error)
        return Error;
    Session = FindSession(Account.Rid);
    New = !Session;
    if (New)
    {
        if (SingleSession && Sessions[0].Account.Rid)
            return ERROR_BUSY;
        Session = FindSession(0);
        if (!Session)
            return ERROR_TOO_MANY_SESS;
        if (!NewSession(Session, &Account))
            goto Fail;
    }
    if (!SetWindowStationUser(Station, &Session->Logon, Session->Sid, GetLengthSid(Session->Sid)) ||
        !SwitchDesktop(Session->Desktop))
        goto Fail;
    Current = Session;
    if (New && !CheckShell(Session))
    {
        SwitchDesktop(Winlogon);
        Current = NULL;
        goto Fail;
    }
    return ERROR_SUCCESS;
Fail:
    Error = GetLastError();
    if (New)
        EndSession(Session);
    return Error ? Error : ERROR_GEN_FAILURE;
}

static DWORD
RunAs(CLIENT *Client)
{
    ACCOUNT Account;
    HANDLE Writer = NULL;
    SECURITY_ATTRIBUTES Attributes = {sizeof(Attributes), NULL, TRUE};
    DWORD Error;
    if (Commands >= ARRAYSIZE(Clients) - 1)
        return ERROR_BUSY;
    Error = Authenticate(Client->Request.Name, Client->Request.Password, &Account);
    if (Error)
        return Error;
    if (!NewSession(&Client->Command, &Account) ||
        !CreatePipe(&Client->Output, &Writer, &Attributes, 16384) ||
        !SetHandleInformation(Client->Output, HANDLE_FLAG_INHERIT, 0) ||
        !(Client->Command.Shell[0] = Launch(&Client->Command, Client->Request.Command, Writer)))
    {
        if (Client->Output)
            CloseHandle(Client->Output);
        Client->Output = NULL;
        EndSession(&Client->Command);
        Error = ERROR_GEN_FAILURE;
    }
    else
        ++Commands;
    if (Writer)
        CloseHandle(Writer);
    return Error;
}

static DWORD
LeaveDesktop(OPERATION Operation)
{
    SESSION *Session = Current;
    LUID None = {0};

    if (Operation == MwSwitch && SingleSession)
        return ERROR_ACCESS_DENIED;
    if (!SwitchDesktop(Winlogon))
        return ERROR_GEN_FAILURE;
    SetWindowStationUser(Station, &None, NULL, 0);
    Current = NULL;
    if (Operation == MwLogoff)
        EndSession(Session);
    ShowLogon(Operation == MwLock ? Session->Account.Name : NULL);
    return ERROR_SUCCESS;
}

static VOID
HandleSas(HWND Dialog)
{
    INT_PTR Action;
    WCHAR Command[MAX_PATH];
    HANDLE Process;

    if (!Current)
    {
        if (!IsWindowVisible(Dialog))
            ShowCredentials();
        return;
    }
    if (!SwitchDesktop(Winlogon))
        return;
    Action = ShowSecurity(Current->Account.Name, !SingleSession);
    if (Action == IDC_SECURITY_LOCK || Action == IDC_SECURITY_SWITCH)
    {
        LeaveDesktop(Action == IDC_SECURITY_LOCK ? MwLock : MwSwitch);
        return;
    }
    if (!SwitchDesktop(Current->Desktop))
    {
        LeaveDesktop(MwLock);
        return;
    }
    if (Action == IDC_SECURITY_TASKMGR)
    {
        ExpandEnvironmentStringsW(L"%SystemRoot%\\system32\\taskmgr.exe", Command, ARRAYSIZE(Command));
        Process = Launch(Current, Command, NULL);
        if (Process)
            CloseHandle(Process);
    }
}

static DWORD
Dispatch(CLIENT *Client)
{
    PSID Sid = ((PTOKEN_USER)Client->Identity)->User.Sid;
    SESSION *Session = Current;
    if (Client->Request.Name[ARRAYSIZE(Client->Request.Name) - 1] ||
        Client->Request.Password[ARRAYSIZE(Client->Request.Password) - 1] ||
        Client->Request.Command[ARRAYSIZE(Client->Request.Command) - 1])
        return ERROR_INVALID_PARAMETER;
    switch (Client->Request.Operation)
    {
        case MwList:
            return ListAccounts(&Client->Response);
        case MwAdd:
        case MwDelete:
        case MwPassword:
            return ChangeAccount(&Client->Request, Sid, Client->Administrator);
        case MwRunAs:
            return RunAs(Client);
        case MwLock:
        case MwSwitch:
        case MwLogoff:
            if (!Session || !EqualSid(Sid, Session->Sid) ||
                !RtlEqualLuid(&Client->Caller.AuthenticationId, &Session->Logon))
                return ERROR_ACCESS_DENIED;
            return LeaveDesktop(Client->Request.Operation);
        default:
            return ERROR_INVALID_PARAMETER;
    }
}

/* Authorize the actual pipe client. No PID, RID or role in a request is trusted. */
static BOOL
Identify(CLIENT *Client)
{
    HANDLE Token;
    DWORD Size;
    BOOL Success;
    BYTE Buffer[2048];
    PTOKEN_GROUPS Groups = (PTOKEN_GROUPS)Buffer;
    DWORD i;

    if (!ImpersonateNamedPipeClient(Client->Pipe))
        return FALSE;
    Success = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token);
    if (!RevertToSelf())
        ExitProcess(ERROR_CANNOT_IMPERSONATE);
    if (!Success)
        return FALSE;
    Success = GetTokenInformation(Token, TokenUser, Client->Identity, sizeof(Client->Identity), &Size) &&
              GetTokenInformation(Token, TokenStatistics, &Client->Caller, sizeof(Client->Caller), &Size) &&
              GetTokenInformation(Token, TokenGroups, Groups, sizeof(Buffer), &Size);
    CloseHandle(Token);
    if (!Success)
        return FALSE;
    Client->Administrator = IsWellKnownSid(((PTOKEN_USER)Client->Identity)->User.Sid, WinLocalSystemSid);
    for (i = 0; i < Groups->GroupCount; ++i)
        if ((Groups->Groups[i].Attributes & SE_GROUP_ENABLED) &&
            IsWellKnownSid(Groups->Groups[i].Sid, WinBuiltinAdministratorsSid))
            Client->Administrator = TRUE;
    return TRUE;
}

static DWORD WINAPI
ControlThread(PVOID Context)
{
    CLIENT *Client = Context;
    DWORD Bytes;
    BYTE Buffer[4096];
    for (;;)
    {
        if (!ConnectNamedPipe(Client->Pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED)
        {
            DisconnectNamedPipe(Client->Pipe);
            Sleep(100);
            continue;
        }
        if (ReadFile(Client->Pipe, &Client->Request, sizeof(Client->Request), &Bytes, NULL) &&
            Bytes == sizeof(Client->Request))
        {
            ZeroMemory(&Client->Response, sizeof(Client->Response));
            if (Identify(Client))
            {
                SetEvent(Client->Pending);
                WaitForSingleObject(Client->Completed, INFINITE);
            }
            else
                Client->Response.Error = ERROR_ACCESS_DENIED;
            SecureZeroMemory(&Client->Request, sizeof(Client->Request));
            WriteFile(Client->Pipe, &Client->Response, sizeof(Client->Response), &Bytes, NULL);
            if (Client->Output)
            {
                while (ReadFile(Client->Output, Buffer, sizeof(Buffer), &Bytes, NULL) && Bytes)
                    if (!WriteFile(Client->Pipe, Buffer, Bytes, &Bytes, NULL))
                        break;
                CloseHandle(Client->Output);
                SetEvent(Client->Pending);
                WaitForSingleObject(Client->Completed, INFINITE);
            }
            FlushFileBuffers(Client->Pipe);
        }
        SecureZeroMemory(&Client->Request, sizeof(Client->Request));
        DisconnectNamedPipe(Client->Pipe);
    }
    return 0;
}

/* The listener never retains session pointers across logoff or user switches. */
static DWORD
RequestElevation(APPINFO_CLIENT *Client)
{
    Elevation = Client;
    SetEvent(Pending[CONTROL_SLOTS]);
    WaitForSingleObject(ElevationDone, INFINITE);
    return Client->Reply.Error;
}

static DWORD
Authorize(CONSENT_DATA *Data, PVOID Context, PHANDLE Token, PVOID *Environment)
{
    SESSION *Admin = Context;
    DWORD Error;

    if (!Data->Credentials)
    {
        if (!Current->FullToken)
            return ERROR_ACCESS_DENIED;
        *Token = Current->FullToken;
        *Environment = Current->Environment;
        return ERROR_SUCCESS;
    }
    Error = Authenticate(Data->User, Data->Password, &Admin->Account);
    SecureZeroMemory(Data->Password, sizeof(Data->Password));
    if (Error || Admin->Account.Role != MwAdmin)
        return ERROR_LOGON_FAILURE;
    if (!CreateLogonToken(Admin) || !PrepareProfile(Admin))
        return ERROR_GEN_FAILURE;
    *Token = Admin->FullToken ? Admin->FullToken : Admin->Token;
    *Environment = Admin->Environment;
    return ERROR_SUCCESS;
}

static DWORD
Elevate(APPINFO_CLIENT *Client)
{
    SESSION Admin = {0};
    DWORD Error;
    if (!Current || !EqualSid(Current->Sid, ((PTOKEN_USER)Client->User)->User.Sid) ||
        !RtlEqualLuid(&Current->Logon, &Client->Statistics.AuthenticationId))
        return ERROR_ACCESS_DENIED;
    Error = AppInfoLaunch(Client, Winlogon, Current->Desktop, Current->DesktopName,
                          Current->Account.Name, Current->Job, Authorize, &Admin);
    EndSession(&Admin);
    return Error;
}

static BOOL
StartControl(VOID)
{
    SECURITY Security;
    HANDLE Thread;
    DWORD i;
    SID Authenticated = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_AUTHENTICATED_USER_RID}};
    if (!SecurityFor(&Security, &Authenticated, FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES,
                     0))
        return FALSE;
    Pending[CONTROL_SLOTS] = CreateEventW(NULL, FALSE, FALSE, NULL);
    ElevationDone = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!Pending[CONTROL_SLOTS] || !ElevationDone || !(Thread = AppInfoListen(RequestElevation)))
        return FALSE;
    CloseHandle(Thread);
    for (i = 0; i < ARRAYSIZE(Clients); ++i)
    {
        CLIENT *Client = &Clients[i];
        Client->Pipe = CreateNamedPipeW(MW_PIPE, PIPE_ACCESS_DUPLEX | (i ? 0 : FILE_FLAG_FIRST_PIPE_INSTANCE),
                                        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, ARRAYSIZE(Clients),
                                        sizeof(RESPONSE), sizeof(REQUEST), 0, &Security.Attributes);
        Pending[i] = Client->Pending = CreateEventW(NULL, FALSE, FALSE, NULL);
        Client->Completed = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!Client->Pending || !Client->Completed || Client->Pipe == INVALID_HANDLE_VALUE)
            return FALSE;
        Thread = CreateThread(NULL, 0, ControlThread, Client, 0, NULL);
        if (!Thread)
            return FALSE;
        CloseHandle(Thread);
    }
    return TRUE;
}

static DWORD
RunDesktop(HWND Dialog)
{
    MSG Message;
    DWORD i, Result;
    BOOL Console = NtConGetSerialPort() != 0;

    for (;;)
    {
        Result = MsgWaitForMultipleObjects(ARRAYSIZE(Pending), Pending, FALSE, 500, QS_ALLINPUT);
        if (Result == WAIT_FAILED)
            return GetLastError();
        if (Result == WAIT_OBJECT_0 + CONTROL_SLOTS)
        {
            Elevation->Reply.Error = Elevate(Elevation);
            SetEvent(ElevationDone);
        }
        else if (Result < WAIT_OBJECT_0 + CONTROL_SLOTS)
        {
            CLIENT *Client = &Clients[Result - WAIT_OBJECT_0];
            if (Client->Output)
            {
                Client->Output = NULL;
                EndSession(&Client->Command);
                --Commands;
            }
            else
                Client->Response.Error = Dispatch(Client);
            SetEvent(Client->Completed);
        }
        ReapLogons();
        if (Result == WAIT_TIMEOUT)
        {
            if (Console)
                CheckSerial();
            for (i = 0; i < ARRAYSIZE(Sessions); ++i)
                if (Sessions[i].Token)
                    CheckShell(&Sessions[i]);
        }
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            if (Message.message == WM_QUIT)
                return Message.wParam;
            if (Message.hwnd == Dialog && Message.message == WM_HOTKEY && Message.wParam == SAS_HOTKEY)
            {
                HandleSas(Dialog);
                continue;
            }
            if (!IsDialogMessageW(Dialog, &Message))
            {
                TranslateMessage(&Message);
                DispatchMessageW(&Message);
            }
        }
    }
}

VOID WINAPI
SessionMain(VOID)
{
    HWND Dialog;
    DWORD Code = ERROR_GEN_FAILURE, Size, Value;
    WCHAR Path[MAX_PATH];

    Size = sizeof(Value);
    SingleSession = !RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ReactOS\\MinWin", L"SingleSession",
                                  RRF_RT_REG_DWORD, NULL, &Value, &Size) && Value;
    ExpandEnvironmentStringsW(L"%SystemRoot%\\system32\\mwsurf.exe", Path, ARRAYSIZE(Path));
    SurfaceManager = GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES;
    if (!InitializeDesktop())
        DbgPrint("mwdesk: station initialization failed %lu\n", GetLastError());
    else if (!InitializeAccounts())
        DbgPrint("mwdesk: account initialization failed %lu\n", GetLastError());
    else if (!StartControl())
        DbgPrint("mwdesk: pipe initialization failed %lu\n", GetLastError());
    else if (!(Dialog = InitializeLogon()))
        DbgPrint("mwdesk: dialog initialization failed %lu\n", GetLastError());
    else if (!RegisterHotKey(Dialog, SAS_HOTKEY, MOD_CONTROL | MOD_ALT, VK_DELETE))
        DbgPrint("mwdesk: SAS registration failed %lu\n", GetLastError());
    else
    {
        StartDhcp();
        StartTermSrv();
        Code = RunDesktop(Dialog);
        UnregisterHotKey(Dialog, SAS_HOTKEY);
    }
    RegisterLogonProcess(GetCurrentProcessId(), FALSE);
    ExitProcess(Code);
}
