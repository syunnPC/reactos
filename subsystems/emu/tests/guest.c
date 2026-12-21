/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Freestanding PE smoke test. Link with the guest ntdll, without a CRT. */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/psfuncs.h>

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    volatile ULONG Counter = 7;
    ULONG Sum = 0;

    while (Counter)
        Sum += Counter--;
    {
        static const char Message[] = "translated\n";
        IO_STATUS_BLOCK Io;
        HANDLE Output = NtCurrentTeb()->ProcessEnvironmentBlock->ProcessParameters->StandardOutput;
        NTSTATUS Status = NtWriteFile(Output, NULL, NULL, NULL, &Io, (PVOID)Message,
                                      sizeof(Message) - 1, NULL, NULL);
        if (Status != STATUS_SUCCESS || Io.Information != sizeof(Message) - 1)
            Sum = 0;
    }
    NtTerminateProcess(NtCurrentProcess(), Sum == 28 ? 42 : 1);
}
