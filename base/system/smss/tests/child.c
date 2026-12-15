/*
 * PROJECT:     ReactOS Session Manager Tests
 * LICENSE:     BSD-2-Clause
 * PURPOSE:     Exercise inherited handles and report the PE subsystem as exit code
 */

#include "../smss.h"

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PRTL_USER_PROCESS_PARAMETERS Params = RtlNormalizeProcessParams(Peb->ProcessParameters);
    IO_STATUS_BLOCK Io;
    CHAR Buffer[64];
    NTSTATUS Status;
    ULONG Type = RtlImageNtHeader(Peb->ImageBaseAddress)->OptionalHeader.Subsystem;

    DbgPrint("smchild: type %lu, pid %p\n", Type, NtCurrentTeb()->ClientId.UniqueProcess);
    if (wcsstr(Params->CommandLine.Buffer, L"/copy"))
    {
        Status = NtReadFile(Params->StandardInput, NULL, NULL, NULL, &Io, Buffer, sizeof(Buffer), NULL, NULL);
        if (NT_SUCCESS(Status))
            Status =
                NtWriteFile(Params->StandardOutput, NULL, NULL, NULL, &Io, Buffer, (ULONG)Io.Information, NULL, NULL);
        if (NT_SUCCESS(Status))
            Status = NtWriteFile(Params->StandardError, NULL, NULL, NULL, &Io, "stderr\r\n", 8, NULL, NULL);
        if (!NT_SUCCESS(Status))
            NtTerminateProcess(NtCurrentProcess(), Status);
    }
    NtTerminateProcess(NtCurrentProcess(), Type);
}
