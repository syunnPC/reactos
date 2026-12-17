/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interactive window station and terminal for the native shell
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <undocuser.h>

#define NTOS_MODE_USER
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/libs/ntcon.h>

BOOL
CreateTerminal(PHANDLE Input, PHANDLE Output);
BOOL
StartSurfaceManager(VOID);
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

static DWORD
RunShell(VOID)
{
    UNICODE_STRING Image = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\ntsh.exe");
    UNICODE_STRING Command = RTL_CONSTANT_STRING(L"ntsh.exe /i");
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    HANDLE Input = NULL, Output = NULL;
    NTSTATUS Status;
    DWORD Code;
    MSG Message;

    if (!NtConGetSerialPort() && !CreateTerminal(&Input, &Output))
        return GetLastError();

    Status = RtlCreateProcessParameters(&Parameters, &Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Parameters->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
    Parameters->StandardInput = Input;
    Parameters->StandardOutput = Parameters->StandardError = Output;
    Process.Size = sizeof(Process);
    Status =
        RtlCreateUserProcess(&Image, OBJ_CASE_INSENSITIVE, Parameters, NULL, NULL, NULL, FALSE, NULL, NULL, &Process);
    RtlDestroyProcessParameters(Parameters);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Input)
    {
        CloseHandle(Input);
        CloseHandle(Output);
    }

    Status = NtResumeThread(Process.ThreadHandle, NULL);
    NtClose(Process.ThreadHandle);
    if (!NT_SUCCESS(Status))
        return Status;

    while (MsgWaitForMultipleObjects(1, &Process.ProcessHandle, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            if (Message.message == WM_QUIT)
                return Message.wParam;
            TranslateMessage(&Message);
            DispatchMessageW(&Message);
        }
    }

    if (!GetExitCodeProcess(Process.ProcessHandle, &Code))
        Code = GetLastError();
    NtClose(Process.ProcessHandle);
    return Code;
}

VOID WINAPI
SessionMain(VOID)
{
    DWORD Code;

    if (!InitializeDesktop())
        Code = GetLastError();
    else
    {
        if (!StartSurfaceManager())
            DbgPrint("mwsess: failed to start the surface manager\n");
        Code = RunShell();
    }
    RegisterLogonProcess(GetCurrentProcessId(), FALSE);
    ExitProcess(Code);
}
