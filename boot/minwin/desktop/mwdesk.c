/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interactive MinWin desktop session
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

typedef struct _PROGRAM
{
    UNICODE_STRING Image;
    UNICODE_STRING Command;
    HANDLE Process;
    DWORD Started;
    DWORD Delay;
} PROGRAM, *PPROGRAM;

static NTSTATUS
StartProgram(PPROGRAM Program)
{
    UNICODE_STRING Desktop = RTL_CONSTANT_STRING(L"WinSta0\\Default");
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    NTSTATUS Status;

    Status = RtlCreateProcessParameters(&Parameters, &Program->Image, NULL, NULL, &Program->Command,
                                        NULL, NULL, &Desktop, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Parameters->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
    Process.Size = sizeof(Process);
    Status = RtlCreateUserProcess(&Program->Image, OBJ_CASE_INSENSITIVE, Parameters,
                                  NULL, NULL, NULL, FALSE, NULL, NULL, &Process);
    RtlDestroyProcessParameters(Parameters);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = SmResumeUserProcess(&Process);
    if (NT_SUCCESS(Status))
        Program->Process = Process.ProcessHandle;
    else
        NtClose(Process.ProcessHandle);
    return Status;
}

static DWORD
RunDesktop(VOID)
{
    PROGRAM Programs[] =
    {
        {RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\mwsurf.exe"), RTL_CONSTANT_STRING(L"mwsurf.exe")},
        {RTL_CONSTANT_STRING(L"\\SystemRoot\\explorer.exe"), RTL_CONSTANT_STRING(L"explorer.exe")},
        {RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\ntsh.exe"), RTL_CONSTANT_STRING(L"ntsh.exe /i")}
    };
    DWORD Count = NtConGetSerialPort() ? ARRAYSIZE(Programs) : ARRAYSIZE(Programs) - 1;
    HANDLE Wait[ARRAYSIZE(Programs)];
    PPROGRAM Active[ARRAYSIZE(Programs)], Program;
    DWORD Index, Running, Timeout, Result, Elapsed;
    NTSTATUS Status;
    MSG Message;

    /* Back off each failed child independently, leaving the other sessions running. */
    for (;;)
    {
        Running = 0;
        Timeout = INFINITE;
        for (Index = 0; Index < Count; ++Index)
        {
            Program = &Programs[Index];
            if (!Program->Process)
            {
                Elapsed = GetTickCount() - Program->Started;
                if (Elapsed < Program->Delay)
                {
                    Timeout = min(Timeout, Program->Delay - Elapsed);
                    continue;
                }
                Program->Started = GetTickCount();
                Status = StartProgram(Program);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint("mwdesk: cannot start %wZ (0x%08lx)\n", &Program->Image, Status);
                    Program->Delay = min(5000, max(500, 2 * Program->Delay));
                    Timeout = min(Timeout, Program->Delay);
                    continue;
                }
            }
            Active[Running] = Program;
            Wait[Running++] = Program->Process;
        }

        Result = MsgWaitForMultipleObjects(Running, Wait, FALSE, Timeout, QS_ALLINPUT);
        if (Result == WAIT_FAILED)
            return GetLastError();
        if (Result == WAIT_TIMEOUT)
            continue;
        if (Result < WAIT_OBJECT_0 + Running)
        {
            Program = Active[Result - WAIT_OBJECT_0];
            CloseHandle(Program->Process);
            Program->Process = NULL;
            if (GetTickCount() - Program->Started >= 10000)
                Program->Delay = 0;
            Program->Delay = min(5000, max(500, 2 * Program->Delay));
            Program->Started = GetTickCount();
            continue;
        }
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            if (Message.message == WM_QUIT)
                return Message.wParam;
            TranslateMessage(&Message);
            DispatchMessageW(&Message);
        }
    }
}

VOID WINAPI
SessionMain(VOID)
{
    DWORD Code = InitializeDesktop() ? RunDesktop() : GetLastError();
    RegisterLogonProcess(GetCurrentProcessId(), FALSE);
    ExitProcess(Code);
}
