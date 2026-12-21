/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Launch the Linux GUI programs in the interactive session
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

#include <reactos/unix.h>
#include "lxlaunch.h"

static BOOL
RootFile(PCWSTR Root, PCWSTR File, PWSTR Path)
{
    DWORD Attributes;
    wcscpy(Path, Root);
    if (Path[wcslen(Path) - 1] != L'\\')
        wcscat(Path, L"\\");
    wcscat(Path, File);
    Attributes = GetFileAttributesW(Path);
    return Attributes != INVALID_FILE_ATTRIBUTES && !(Attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL
FindShell(PWSTR Path)
{
    UNICODE_STRING Root;
    DWORD Mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    BOOL Found = FALSE;

    if (NT_SUCCESS(RtlQueryUnixRoot(L"Linux", &Root)))
    {
        Found = Root.Length < MAX_PATH * sizeof(WCHAR) &&
                RootFile(Root.Buffer, L"usr\\bin\\weston", Path) &&
                RootFile(Root.Buffer, L"bin\\sh", Path) &&
                SetEnvironmentVariableW(L"LX_ROOTFS", Root.Buffer);
        RtlFreeUnicodeString(&Root);
    }
    SetErrorMode(Mode);
    return Found;
}

static NTSTATUS
StartShell(HANDLE Input, HANDLE Output, PHANDLE Child, PWSTR Path, PCWSTR Script, PCWSTR Args)
{
    WCHAR Prefix[MAX_PATH + 48], *Line, *Cursor;
    UNICODE_STRING Image, Command;
    SIZE_T Size;
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    NTSTATUS Status;

    /* The scripts live with Windows, even when Linux is on another volume. */
    wsprintfW(Prefix, L"/bin/sh \"/mnt/%c%s/system32/%s\" ", RtlDowncaseUnicodeChar(SharedUserData->NtSystemRoot[0]),
              SharedUserData->NtSystemRoot + 2, Script);
    for (Cursor = Prefix; *Cursor; ++Cursor)
        if (*Cursor == L'\\')
            *Cursor = L'/';
    Size = (wcslen(Prefix) + wcslen(Args) + 1) * sizeof(WCHAR);
    if (Size > UNICODE_STRING_MAX_BYTES)
        return STATUS_NAME_TOO_LONG;
    Line = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Line)
        return STATUS_NO_MEMORY;
    wcscpy(Line, Prefix);
    wcscat(Line, Args);
    RtlInitUnicodeString(&Command, Line);
    RtlInitUnicodeString(&Image, Path);
    DbgPrint("Linux GUI: %ws %ws\n", Path, Prefix);
    SetEnvironmentVariableW(L"LX_DRM_BACKEND", L"hosted");
    Status = RtlCreateProcessParameters(&Parameters, &Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL);
    HeapFree(GetProcessHeap(), 0, Line);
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
        DbgPrint("Linux GUI: %s", Text);
    }
    CloseHandle(Pipe);
    return 0;
}

VOID WINAPI
LaunchLinux(PCWSTR Script, PCWSTR Args, HWND (*CreateEditor)(VOID))
{
    HANDLE Input, Read, Write, Thread, Child = NULL;
    HWND Editor = NULL;
    DWORD ExitCode = 1;
    NTSTATUS Status;
    MSG Message;
    WCHAR Path[MAX_PATH + 24] = L"\\??\\";
    WCHAR Error[128];

    if (!FindShell(Path + 4))
    {
        MessageBoxW(NULL, L"Linux rootfs (usr\\bin\\weston and bin\\sh) was not found on any volume or LX_ROOTFS.",
                    L"Linux GUI", MB_ICONERROR);
        ExitProcess(1);
    }
    Input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (Input == INVALID_HANDLE_VALUE || !CreatePipe(&Read, &Write, NULL, 0))
    {
        MessageBoxW(NULL, L"Could not redirect the Linux standard streams.", L"Linux GUI", MB_ICONERROR);
        ExitProcess(1);
    }
    Thread = CreateThread(NULL, 0, ReadLog, Read, 0, NULL);
    if (!Thread)
    {
        MessageBoxW(NULL, L"Could not start the Linux log reader.", L"Linux GUI", MB_ICONERROR);
        ExitProcess(1);
    }
    CloseHandle(Thread);
    Status = StartShell(Input, Write, &Child, Path, Script, Args);
    CloseHandle(Write);
    CloseHandle(Input);
    if (!NT_SUCCESS(Status))
    {
        wsprintfW(Error, L"Could not start /bin/sh (0x%08lx).", Status);
        MessageBoxW(NULL, Error, L"Linux GUI", MB_ICONERROR);
        ExitProcess(1);
    }
    if (CreateEditor)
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
        wsprintfW(Error, L"Linux program exited with status %lu. Check the debug log.", ExitCode);
        MessageBoxW(NULL, Error, L"Linux GUI", MB_ICONERROR);
    }
    ExitProcess(ExitCode);
}
