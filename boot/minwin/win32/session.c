/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interactive window station and terminal for the native shell
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <wingdi.h>
#include <winuser.h>
#include <undocuser.h>

#define NTOS_MODE_USER
#include <ndk/lpctypes.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/libs/ntcon.h>
#include <reactos/subsys/sm/smmsg.h>

BOOL
CreateTerminal(PHANDLE Input, PHANDLE Output);
BOOL WINAPI SetWindowStationUser(HWINSTA, PLUID, PSID, DWORD);

static BOOL
InitializeDesktop(VOID)
{
    HWINSTA Station;
    HDESK Desktop;
    HDC Screen;
    HANDLE Token;
    TOKEN_STATISTICS Statistics;
    DWORD Size;
    BOOL Success;

    if (!RegisterLogonProcess(GetCurrentProcessId(), TRUE))
        return FALSE;

    Station = CreateWindowStationW(L"WinSta0", 0, MAXIMUM_ALLOWED, NULL);
    if (!Station || !SetProcessWindowStation(Station))
        return FALSE;

    Desktop = CreateDesktopW(L"Default", NULL, NULL, 0, MAXIMUM_ALLOWED, NULL);
    if (!Desktop || !SetThreadDesktop(Desktop) || !SwitchDesktop(Desktop))
        return FALSE;

    /* Associate the interactive station with the actual logon session. */
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
        return FALSE;
    Success = GetTokenInformation(Token, TokenStatistics, &Statistics, sizeof(Statistics), &Size);
    CloseHandle(Token);
    if (!Success || !SetWindowStationUser(Station, &Statistics.AuthenticationId, NULL, 0))
        return FALSE;

    /* Activate the display before creating any application windows. */
    Screen = GetDC(NULL);
    if (!Screen)
        return FALSE;
    PaintDesktop(Screen);
    ReleaseDC(NULL, Screen);
    return UpdatePerUserSystemParameters(0, TRUE);
}

static NTSTATUS
StartProgram(PUNICODE_STRING Image, PUNICODE_STRING Command, HANDLE Input, HANDLE Output, PHANDLE Handle)
{
    UNICODE_STRING Desktop = RTL_CONSTANT_STRING(L"WinSta0\\Default");
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    NTSTATUS Status;

    Status = RtlCreateProcessParameters(&Parameters, Image, NULL, NULL, Command, NULL, NULL, &Desktop, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Parameters->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
    Parameters->StandardInput = Input;
    Parameters->StandardOutput = Parameters->StandardError = Output;
    Process.Size = sizeof(Process);
    Status =
        RtlCreateUserProcess(Image, OBJ_CASE_INSENSITIVE, Parameters, NULL, NULL, NULL, FALSE, NULL, NULL, &Process);
    RtlDestroyProcessParameters(Parameters);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SmResumeUserProcess(&Process);
    if (!NT_SUCCESS(Status))
        NtClose(Process.ProcessHandle);
    else
        *Handle = Process.ProcessHandle;
    return Status;
}

static NTSTATUS NTAPI
ReadManager(PWSTR Name, ULONG Type, PVOID Data, ULONG Size, PVOID Context, PVOID EntryContext)
{
    PCWSTR Path = Data;

    if (Type != REG_SZ || Size < sizeof(WCHAR) || Size > MAXUSHORT || Size % sizeof(WCHAR) ||
        Path[Size / sizeof(WCHAR) - 1] || (*Path && *Path != L'\\'))
        return STATUS_INVALID_PARAMETER;
    return RtlCreateUnicodeString(Context, Path) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

static BOOL
StartManager(BOOL Initial, PHANDLE Process)
{
    RTL_QUERY_REGISTRY_TABLE Query[] = {{ReadManager, RTL_QUERY_REGISTRY_NOEXPAND, L"MinWinSurfaceManager"}, {NULL}};
    UNICODE_STRING Image = {0}, Command;
    HANDLE Wait[2] = {NULL, NULL};
    NTSTATUS Status;
    BOOL Enabled;

    RtlQueryRegistryValues(RTL_REGISTRY_CONTROL, L"Session Manager", Query, &Image, NULL);
    if (!Image.Buffer)
        RtlCreateUnicodeString(&Image, L"\\SystemRoot\\System32\\mwsurf.exe");
    Enabled = Image.Length != 0;
    if (Enabled)
    {
        if (Initial)
            Wait[1] = CreateEventW(NULL, TRUE, FALSE, L"ReactOS.Surface.Ready");
        RtlInitUnicodeString(&Command, wcsrchr(Image.Buffer, L'\\') + 1);
        Status = StartProgram(&Image, &Command, NULL, NULL, &Wait[0]);
        if (!NT_SUCCESS(Status))
            DbgPrint("mwsess: cannot start %wZ (0x%08lx)\n", &Image, Status);
        else if (Wait[1])
            WaitForMultipleObjects(2, Wait, FALSE, 10000);
        if (Wait[1])
            CloseHandle(Wait[1]);
    }
    RtlFreeUnicodeString(&Image);
    *Process = Wait[0];
    return Enabled;
}

static DWORD
RunShell(VOID)
{
    UNICODE_STRING Image = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\ntsh.exe");
    UNICODE_STRING Command = RTL_CONSTANT_STRING(L"ntsh.exe /i");
    HANDLE Input = NULL, Output = NULL, Wait[2];
    NTSTATUS Status;
    DWORD Code, Result, Count;
    DWORD Started, Delay = 500;
    UINT_PTR Restart = 0;
    BOOL Enabled;
    MSG Message;

    Enabled = StartManager(TRUE, &Wait[1]);
    Started = GetTickCount();
    if (!NtConGetSerialPort() && !CreateTerminal(&Input, &Output))
        return GetLastError();

    Status = StartProgram(&Image, &Command, Input, Output, &Wait[0]);
    if (Input)
    {
        CloseHandle(Input);
        CloseHandle(Output);
    }

    if (!NT_SUCCESS(Status))
        return Status;

    /* NTINIT owns the job lifetime. Keep the terminal responsive during restart backoff. */
    for (;;)
    {
        if (Enabled && !Wait[1] && !Restart)
        {
            Restart = SetTimer(NULL, 0, Delay, NULL);
            Delay = min(Delay * 2, 5000);
        }
        Count = Wait[1] ? 2 : 1;
        Result = MsgWaitForMultipleObjects(Count, Wait, FALSE, INFINITE, QS_ALLINPUT);
        if (Result == WAIT_OBJECT_0 || Result == WAIT_FAILED)
            break;
        if (Count == 2 && Result == WAIT_OBJECT_0 + 1)
        {
            CloseHandle(Wait[1]);
            Wait[1] = NULL;
            if (GetTickCount() - Started >= 10000)
                Delay = 500;
            continue;
        }
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            if (Message.message == WM_QUIT)
                return Message.wParam;
            if (Restart && !Message.hwnd && Message.message == WM_TIMER && Message.wParam == Restart)
            {
                KillTimer(NULL, Restart);
                Restart = 0;
                Enabled = StartManager(FALSE, &Wait[1]);
                Started = GetTickCount();
                continue;
            }
            TranslateMessage(&Message);
            DispatchMessageW(&Message);
        }
    }

    if (Result == WAIT_FAILED || !GetExitCodeProcess(Wait[0], &Code))
        Code = GetLastError();
    NtClose(Wait[0]);
    return Code;
}

VOID WINAPI
SessionMain(VOID)
{
    DWORD Code = InitializeDesktop() ? RunShell() : GetLastError();
    RegisterLogonProcess(GetCurrentProcessId(), FALSE);
    ExitProcess(Code);
}
