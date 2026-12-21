/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <sddl.h>
#include <stdio.h>
#include <wchar.h>
#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/rtlfuncs.h>
#include "broker.h"

static HANDLE Pipe;
static APPINFO_DISPATCH Dispatch;

/* Resolve both the sender of the pipe message and the process that opened
 * the pipe. Never accept a client-supplied PID, desktop, token or role. */
static BOOL
Identify(APPINFO_CLIENT *Client)
{
    DWORD Pid, Size;
    IO_STATUS_BLOCK Io;
    TOKEN_STATISTICS Sender;
    BYTE User[sizeof(Client->User)];
    HANDLE Token;
    BOOL Ok;

    if (!NT_SUCCESS(NtFsControlFile(Pipe, NULL, NULL, NULL, &Io, FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE,
                                    "ClientProcessId", sizeof("ClientProcessId"), &Pid, sizeof(Pid))) ||
        Io.Information != sizeof(Pid) || !ImpersonateNamedPipeClient(Pipe))
        return FALSE;
    Ok = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token);
    if (!RevertToSelf())
        ExitProcess(ERROR_CANNOT_IMPERSONATE);
    if (!Ok)
        return FALSE;
    Ok = GetTokenInformation(Token, TokenStatistics, &Sender, sizeof(Sender), &Size) &&
         GetTokenInformation(Token, TokenUser, User, sizeof(User), &Size);
    CloseHandle(Token);
    if (!Ok || Sender.ImpersonationLevel < SecurityIdentification)
        return FALSE;

    Client->Process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, Pid);
    return Client->Process && OpenProcessToken(Client->Process, TOKEN_QUERY | TOKEN_DUPLICATE, &Client->Token) &&
           GetTokenInformation(Client->Token, TokenStatistics, &Client->Statistics, sizeof(Client->Statistics), &Size) &&
           GetTokenInformation(Client->Token, TokenElevationType, &Client->Type, sizeof(Client->Type), &Size) &&
           GetTokenInformation(Client->Token, TokenUser, Client->User, sizeof(Client->User), &Size) &&
           RtlEqualLuid(&Sender.AuthenticationId, &Client->Statistics.AuthenticationId) &&
           EqualSid(((PTOKEN_USER)User)->User.Sid, ((PTOKEN_USER)Client->User)->User.Sid);
}

static BOOL
ValidPath(PCWSTR Path)
{
    return ((Path[0] >= L'A' && Path[0] <= L'Z') || (Path[0] >= L'a' && Path[0] <= L'z')) &&
           Path[1] == L':' && Path[2] == L'\\' && !wcschr(Path, L'"');
}

static DWORD WINAPI
Listen(PVOID Parameter)
{
    APPINFO_CLIENT Client;
    APPINFO_REQUEST *Request = &Client.Request;
    DWORD Bytes;
    for (;;)
    {
        if (!ConnectNamedPipe(Pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED)
        {
            DisconnectNamedPipe(Pipe);
            Sleep(50);
            continue;
        }
        ZeroMemory(&Client, sizeof(Client));
        if (ReadFile(Pipe, Request, sizeof(*Request), &Bytes, NULL) && Bytes == sizeof(*Request))
        {
            Client.Reply.Error = ERROR_INVALID_PARAMETER;
            if (!Request->Image[ARRAYSIZE(Request->Image) - 1] &&
                !Request->Directory[ARRAYSIZE(Request->Directory) - 1] &&
                !Request->Arguments[ARRAYSIZE(Request->Arguments) - 1] &&
                ValidPath(Request->Image) && ValidPath(Request->Directory))
                Client.Reply.Error = Identify(&Client) ? Dispatch(&Client) : ERROR_ACCESS_DENIED;
            if (Client.Token)
                CloseHandle(Client.Token);
            if (Client.Process)
                CloseHandle(Client.Process);
            WriteFile(Pipe, &Client.Reply, sizeof(Client.Reply), &Bytes, NULL);
            FlushFileBuffers(Pipe);
        }
        DisconnectNamedPipe(Pipe);
    }
    return 0;
}

HANDLE
AppInfoListen(APPINFO_DISPATCH Callback)
{
    SECURITY_ATTRIBUTES Security = {sizeof(Security)};
    HANDLE Thread;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;0x12008b;;;IU)", SDDL_REVISION_1, &Security.lpSecurityDescriptor, NULL))
        return NULL;
    Dispatch = Callback;
    Pipe = CreateNamedPipeW(APPINFO_PIPE, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1,
                            sizeof(APPINFO_REPLY), sizeof(APPINFO_REQUEST), 0, &Security);
    LocalFree(Security.lpSecurityDescriptor);
    if (Pipe == INVALID_HANDLE_VALUE)
        return NULL;
    Thread = CreateThread(NULL, 0, Listen, NULL, 0, NULL);
    if (!Thread)
        CloseHandle(Pipe);
    return Thread;
}

typedef struct
{
    HDESK Desktop;
    HWND Foreground;
    CONSENT_DATA *Data;
} CAPTURE;

static DWORD WINAPI
Snapshot(PVOID Parameter)
{
    CAPTURE *Capture = Parameter;
    CONSENT_DATA *Data = Capture->Data;
    BITMAPINFO Info = {{sizeof(BITMAPINFOHEADER)}};
    HDC Screen, Memory;
    HBITMAP Bitmap, Old;
    DWORD i;
    BOOL Ok = FALSE;

    if (!SetThreadDesktop(Capture->Desktop) || !(Screen = GetDC(NULL)))
        return FALSE;
    Capture->Foreground = GetForegroundWindow();
    Memory = CreateCompatibleDC(Screen);
    Bitmap = CreateCompatibleBitmap(Screen, Data->Width, Data->Height);
    if (Memory && Bitmap)
    {
        Old = SelectObject(Memory, Bitmap);
        Ok = BitBlt(Memory, 0, 0, Data->Width, Data->Height, Screen, 0, 0, SRCCOPY);
        SelectObject(Memory, Old);
        Info.bmiHeader.biWidth = Data->Width;
        Info.bmiHeader.biHeight = -(LONG)Data->Height;
        Info.bmiHeader.biPlanes = 1;
        Info.bmiHeader.biBitCount = 32;
        Ok = Ok && GetDIBits(Screen, Bitmap, 0, Data->Height, Data->Pixels, &Info, DIB_RGB_COLORS);
        if (Ok)
            for (i = 0; i < Data->Width * Data->Height; ++i)
                Data->Pixels[i] = (Data->Pixels[i] & 0xfefefe) >> 1;
    }
    if (Bitmap)
        DeleteObject(Bitmap);
    if (Memory)
        DeleteDC(Memory);
    ReleaseDC(NULL, Screen);
    return Ok;
}

static BOOL
IsInputDesktop(HDESK Desktop)
{
    WCHAR Expected[128], Active[128];
    DWORD Size;
    HDESK Input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    BOOL Ok;
    if (!Input)
        return FALSE;
    Ok = GetUserObjectInformationW(Desktop, UOI_NAME, Expected, sizeof(Expected), &Size) &&
         GetUserObjectInformationW(Input, UOI_NAME, Active, sizeof(Active), &Size) &&
         !_wcsicmp(Expected, Active);
    CloseDesktop(Input);
    return Ok;
}

static DWORD
Prompt(APPINFO_CLIENT *Client, HDESK Secure, HDESK Desktop, PCWSTR Name,
       APPINFO_AUTHORIZE Authorize, PVOID Context, PHANDLE Token, PVOID *Environment)
{
    SECURITY_ATTRIBUTES Security = {sizeof(Security), NULL, TRUE};
    STARTUPINFOW Startup = {sizeof(Startup)};
    PROCESS_INFORMATION Process;
    DWORD Width = GetSystemMetrics(SM_CXSCREEN), Height = GetSystemMetrics(SM_CYSCREEN);
    DWORD Code, Error = ERROR_CANCELLED;
    HANDLE Mapping, Thread;
    WCHAR Image[MAX_PATH], Command[MAX_PATH + 32];
    CONSENT_DATA *Data;
    CAPTURE Capture = {0};

    if (!Width || !Height || Width > 16384 || Height > 16384 || !IsInputDesktop(Desktop))
        return ERROR_ACCESS_DENIED;
    Mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &Security, PAGE_READWRITE, 0,
                                 sizeof(*Data) + Width * Height * sizeof(DWORD), NULL);
    if (!Mapping)
        return GetLastError();
    Data = MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, 0);
    if (!Data)
    {
        Error = GetLastError();
        CloseHandle(Mapping);
        return Error;
    }
    Data->Width = Width;
    Data->Height = Height;
    Data->Request = Client->Request;
    Data->Credentials = Client->Type != TokenElevationTypeLimited;
    lstrcpynW(Data->Requester, Name, ARRAYSIZE(Data->Requester));
    Capture.Desktop = Desktop;
    Capture.Data = Data;
    Thread = CreateThread(NULL, 0, Snapshot, &Capture, 0, NULL);
    if (Thread)
    {
        WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
    }

    Code = GetSystemDirectoryW(Image, ARRAYSIZE(Image));
    if (!Code || Code + ARRAYSIZE(L"\\consent.exe") > ARRAYSIZE(Image))
        goto Done;
    wcscat(Image, L"\\consent.exe");
    _swprintf(Command, L"\"%s\" %lu", Image, HandleToUlong(Mapping));
    Startup.lpDesktop = APPINFO_DESKTOP;
    if (!IsInputDesktop(Desktop) || !SwitchDesktop(Secure))
    {
        Error = ERROR_ACCESS_DENIED;
        goto Done;
    }
    if (CreateProcessW(Image, Command, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Process))
    {
        CloseHandle(Process.hThread);
        if (WaitForSingleObject(Process.hProcess, 120000) != WAIT_OBJECT_0)
        {
            TerminateProcess(Process.hProcess, ERROR_CANCELLED);
            WaitForSingleObject(Process.hProcess, INFINITE);
        }
        else if (GetExitCodeProcess(Process.hProcess, &Code) && Code == IDYES && IsInputDesktop(Secure))
            Error = ERROR_SUCCESS;
        CloseHandle(Process.hProcess);
    }
    else
        Error = GetLastError();
    if (!SwitchDesktop(Desktop))
        Error = ERROR_ACCESS_DENIED;
    else if (Capture.Foreground && IsWindow(Capture.Foreground))
        SetForegroundWindow(Capture.Foreground);
    if (!Error)
        Error = Authorize(Data, Context, Token, Environment);
Done:
    SecureZeroMemory(Data, sizeof(*Data));
    UnmapViewOfFile(Data);
    CloseHandle(Mapping);
    return Error;
}

DWORD
AppInfoLaunch(APPINFO_CLIENT *Client, HDESK Secure, HDESK Desktop, PWSTR DesktopName,
              PCWSTR Name, HANDLE Job, APPINFO_AUTHORIZE Authorize, PVOID Context)
{
    HANDLE Token = NULL, Remote, Image;
    PVOID Environment = NULL;
    DWORD Error, Size;
    TOKEN_ELEVATION Elevation;
    STARTUPINFOW Startup = {sizeof(Startup)};
    PROCESS_INFORMATION Process;
    WCHAR Command[MAX_PATH + ARRAYSIZE(Client->Request.Arguments) + 4];
    SECURITY_ATTRIBUTES Security = {sizeof(Security)};

    Image = CreateFileW(Client->Request.Image, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (Image == INVALID_HANDLE_VALUE)
        return GetLastError();
    Error = Prompt(Client, Secure, Desktop, Name, Authorize, Context, &Token, &Environment);
    if (Error)
        goto Done;
    if (!GetTokenInformation(Token, TokenElevation, &Elevation, sizeof(Elevation), &Size) ||
        !Elevation.TokenIsElevated || WaitForSingleObject(Client->Process, 0) != WAIT_TIMEOUT)
    {
        Error = ERROR_ACCESS_DENIED;
        goto Done;
    }

    Startup.lpDesktop = DesktopName;
    Startup.dwFlags = STARTF_USESHOWWINDOW;
    Startup.wShowWindow = Client->Request.Show;
    _swprintf(Command, L"\"%s\" %s", Client->Request.Image, Client->Request.Arguments);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:SYG:SYD:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1, &Security.lpSecurityDescriptor, NULL))
    {
        Error = GetLastError();
        goto Done;
    }
    if (!CreateProcessAsUserW(Token, Client->Request.Image, Command, &Security, &Security, FALSE,
                              CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                              Environment, Client->Request.Directory, &Startup, &Process))
        Error = GetLastError();
    else
    {
        if ((Job && !AssignProcessToJobObject(Job, Process.hProcess)) ||
            !DuplicateHandle(GetCurrentProcess(), Process.hProcess, Client->Process, &Remote,
                             SYNCHRONIZE, FALSE, 0) || ResumeThread(Process.hThread) == (DWORD)-1)
        {
            Error = GetLastError();
            TerminateProcess(Process.hProcess, Error);
        }
        else
            Client->Reply.ProcessHandle = HandleToUlong(Remote);
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
    }
    LocalFree(Security.lpSecurityDescriptor);
Done:
    CloseHandle(Image);
    return Error;
}
