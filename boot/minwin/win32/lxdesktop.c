/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Launch the Linux desktop in the interactive session
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#define NTOS_MODE_USER
#include <ndk/lpctypes.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/elf/reactos.h>
#include <reactos/subsys/sm/smmsg.h>

static NTSTATUS
StartDesktop(HANDLE Input, HANDLE Output, PHANDLE Child)
{
    WCHAR Path[] = L"\\??\\C:\\bin\\sh";
    UNICODE_STRING Image, Command = RTL_CONSTANT_STRING(L"/bin/sh /reactos/system32/lxdesktop.sh");
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    NTSTATUS Status;

    Path[4] = SharedUserData->NtSystemRoot[0];
    RtlInitUnicodeString(&Image, Path);
    SetEnvironmentVariableW(L"LX_DRM_BACKEND", L"hosted");
    Status = RtlCreateProcessParameters(&Parameters, &Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Parameters->StandardInput = Input;
    Parameters->StandardOutput = Parameters->StandardError = Output;
    Parameters->ConsoleHandle = INVALID_HANDLE_VALUE;
    Parameters->WindowFlags |= STARTF_USESTDHANDLES;
    Parameters->Flags |= RTL_USER_PROCESS_PARAMETERS_NX | RTL_USER_PROCESS_PARAMETERS_LINUX;
    Process.Size = sizeof(Process);
    Status = RtlCreateUserProcess(&Image, OBJ_CASE_INSENSITIVE, Parameters, NULL, NULL, NULL,
                                  FALSE, NULL, NULL, &Process);
    RtlDestroyProcessParameters(Parameters);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SmResumeUserProcess(&Process);
    if (NT_SUCCESS(Status))
        *Child = Process.ProcessHandle;
    else
        CloseHandle(Process.ProcessHandle);
    return Status;
}

static DWORD WINAPI
ReadLog(PVOID Parameter)
{
    HANDLE Pipe = Parameter;
    DWORD Length;
    CHAR Text[480];

    while (ReadFile(Pipe, Text, sizeof(Text) - 1, &Length, NULL) && Length)
    {
        Text[Length] = 0;
        DbgPrint("lxdesktop: %s", Text);
    }
    CloseHandle(Pipe);
    return 0;
}

static LRESULT CALLBACK
EditorProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    HWND Edit = GetDlgItem(Window, 1);

    switch (Message)
    {
        case WM_CREATE:
            Edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", NULL,
                                   WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                                   0, 0, 0, 0, Window, (HMENU)1, GetModuleHandleW(NULL), NULL);
            if (!Edit)
                return -1;
            SendMessageW(Edit, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), FALSE);
            SendMessageW(Edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
            return 0;
        case WM_SIZE:
            MoveWindow(Edit, 0, 0, LOWORD(lParam), HIWORD(lParam), TRUE);
            return 0;
        case WM_SETFOCUS:
            SetFocus(Edit);
            return 0;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static HWND
CreateEditor(VOID)
{
    WNDCLASSW Class = {0};
    INT Width = GetSystemMetrics(SM_CXSCREEN);
    INT Left = Width >= 1366 ? 1000 : Width >= 1024 ? 840 : 680;

    Class.lpfnWndProc = EditorProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    Class.lpszClassName = L"MinWinEditor";
    if (!RegisterClassW(&Class))
        return NULL;
    Left = min(Left, Width - 220);
    return CreateWindowW(Class.lpszClassName, L"ReactOS Win32 Editor", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                         Left, 24, Width - Left - 20, 300, NULL, NULL, Class.hInstance, NULL);
}

VOID WINAPI
DesktopMain(VOID)
{
    HANDLE Input, Read, Write, Thread, Child = NULL;
    HWND Editor = NULL;
    DWORD ExitCode = 1;
    NTSTATUS Status;
    MSG Message;
    WCHAR Weston[] = L"C:\\usr\\bin\\weston";
    WCHAR Error[128];

    Weston[0] = SharedUserData->NtSystemRoot[0];
    if (GetFileAttributesW(Weston) == INVALID_FILE_ATTRIBUTES)
    {
        MessageBoxW(NULL, L"Weston is missing. Build the RAM disk with MINWIN_LINUX_ROOTFS.",
                    L"Linux Desktop", MB_ICONERROR);
        ExitProcess(1);
    }
    Input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (Input == INVALID_HANDLE_VALUE || !CreatePipe(&Read, &Write, NULL, 0))
    {
        MessageBoxW(NULL, L"Could not redirect the Linux standard streams.", L"Linux Desktop", MB_ICONERROR);
        ExitProcess(1);
    }
    Thread = CreateThread(NULL, 0, ReadLog, Read, 0, NULL);
    if (!Thread)
    {
        MessageBoxW(NULL, L"Could not start the Linux log reader.", L"Linux Desktop", MB_ICONERROR);
        ExitProcess(1);
    }
    CloseHandle(Thread);
    Status = StartDesktop(Input, Write, &Child);
    CloseHandle(Write);
    CloseHandle(Input);
    if (!NT_SUCCESS(Status))
    {
        wsprintfW(Error, L"Could not start /bin/sh (0x%08lx).", Status);
        MessageBoxW(NULL, Error, L"Linux Desktop", MB_ICONERROR);
        ExitProcess(1);
    }
    if (wcsstr(GetCommandLineW(), L"--demo"))
        Editor = CreateEditor();
    while (MsgWaitForMultipleObjects(1, &Child, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&Message);
            DispatchMessageW(&Message);
        }
    }
    GetExitCodeProcess(Child, &ExitCode);
    CloseHandle(Child);
    if (Editor && IsWindow(Editor))
        DestroyWindow(Editor);
    if (ExitCode)
    {
        wsprintfW(Error, L"Linux desktop exited with status %lu. Check the debug log.", ExitCode);
        MessageBoxW(NULL, Error, L"Linux Desktop", MB_ICONERROR);
    }
    ExitProcess(ExitCode);
}
