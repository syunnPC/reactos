/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Launch ntelf.elf and linuxabi from Win32
 */

#include <windows.h>

NTSYSAPI ULONG __cdecl DbgPrint(PCSTR Format, ...);

static PROCESS_INFORMATION Child;

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntelfwin32: line %d failed: %s, error %lu\n", __LINE__, #Expression, GetLastError()); \
        if (Child.hProcess) TerminateProcess(Child.hProcess, 1); \
        ExitProcess(1); \
    } \
} while (0)

static VOID
Launch(BOOL Linux, BOOL Suspended)
{
    WCHAR Command[] = L"ntelf.elf \"test value\" \x65e5\x672c\x8a9e \"\"";
    WCHAR LinuxCommand[] = L"linuxabi";
    WCHAR Environment[] = L"NTELF_TEST=\x74b0\x5883\0NTELF_PIPE=1\0";
    WCHAR Directory[MAX_PATH], Path[MAX_PATH];
    SECURITY_ATTRIBUTES Security = {sizeof(Security), NULL, TRUE};
    STARTUPINFOW Startup = {sizeof(Startup)};
    HANDLE Input, Output;
    DWORD Code, Length, Flags = CREATE_UNICODE_ENVIRONMENT;
    CHAR Buffer[64];

    Length = GetSystemDirectoryW(Directory, MAX_PATH);
    Check(Length && Length < MAX_PATH - 12);
    lstrcpyW(Path, Directory);
    lstrcatW(Path, Linux ? L"\\linuxabi" : L"\\ntelf.elf");
    Directory[3] = 0;
    Check(CreatePipe(&Input, &Output, &Security, 0));
    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = Input;
    Startup.hStdOutput = Startup.hStdError = Output;
    if (Suspended)
        Flags |= CREATE_SUSPENDED;
    Check(CreateProcessW(Path, Linux ? LinuxCommand : Command, NULL, NULL, TRUE, Flags, Environment,
                         Directory, &Startup, &Child));
    Check(Child.dwProcessId && Child.dwThreadId && Child.hProcess && Child.hThread);
    CloseHandle(Output);
    if (Suspended)
    {
        Check(WaitForSingleObject(Child.hProcess, 0) == WAIT_TIMEOUT);
        Check(GetExitCodeProcess(Child.hProcess, &Code) && Code == STILL_ACTIVE);
        Check(ResumeThread(Child.hThread) == 1);
    }
    Check(WaitForSingleObject(Child.hProcess, 10000) == WAIT_OBJECT_0);
    Check(GetExitCodeProcess(Child.hProcess, &Code));
    if (Code != (Linux ? 0 : 42))
        DbgPrint("ntelfwin32: %S exited with %lx\n", Path, Code);
    Check(Code == (Linux ? 0 : 42));
    Check(ReadFile(Input, Buffer, sizeof(Buffer) - 1, &Length, NULL));
    Buffer[Length] = 0;
    Check(!lstrcmpA(Buffer, Linux ? "linuxabi passed\n" : "native ELF passed\n"));
    CloseHandle(Input);
    CloseHandle(Child.hThread);
    CloseHandle(Child.hProcess);
    Child.hProcess = NULL;
}

VOID
mainCRTStartup(VOID)
{
    Launch(FALSE, FALSE);
    Launch(FALSE, TRUE);
    Launch(TRUE, FALSE);
    Launch(TRUE, TRUE);
    DbgPrint("ntelfwin32: passed\n");
    ExitProcess(0);
}
