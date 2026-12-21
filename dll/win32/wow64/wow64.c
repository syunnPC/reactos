/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/cmfuncs.h>
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>

#define PTR32(x) UlongToPtr(x)
#define HANDLE32(x) LongToHandle((LONG)(x))

static VOID
String32(PVOID Source, PUNICODE_STRING String)
{
    PULONG Words = Source;
    String->Length = LOWORD(Words[0]);
    String->MaximumLength = HIWORD(Words[0]);
    String->Buffer = PTR32(Words[1]);
}

static NTSTATUS
OpenObject(PULONG A, BOOLEAN Key)
{
    PULONG O = PTR32(A[2]);
    OBJECT_ATTRIBUTES Object;
    UNICODE_STRING Name, Root = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\");
    UNICODE_STRING Redirect = RTL_CONSTANT_STRING(L"\\SystemRoot\\SysWOW64\\");
    IO_STATUS_BLOCK Io = {0};
    HANDLE Handle;
    NTSTATUS Status;
    PWSTR Buffer = NULL;

    if (!O || O[0] != 24 || !O[2] || O[4] || O[5])
        return STATUS_INVALID_PARAMETER;
    String32(PTR32(O[2]), &Name);
    if ((Name.Length & 1) || Name.Length > Name.MaximumLength)
        return STATUS_INVALID_PARAMETER;
    if (!Key && !O[1] && RtlPrefixUnicodeString(&Root, &Name, TRUE))
    {
        Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Name.Length);
        if (!Buffer)
            return STATUS_NO_MEMORY;
        RtlCopyMemory(Buffer, Redirect.Buffer, Redirect.Length);
        RtlCopyMemory((PUCHAR)Buffer + Redirect.Length, (PUCHAR)Name.Buffer + Root.Length, Name.Length - Root.Length);
        Name.Buffer = Buffer;
        Name.MaximumLength = Name.Length;
    }
    InitializeObjectAttributes(&Object, &Name, O[3], HANDLE32(O[1]), NULL);
    if (Key)
        Status = NtOpenKey(&Handle, A[1], &Object);
    else
    {
        PULONG Out = PTR32(A[3]);
        if (!(A[8] & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)))
            Status = STATUS_NOT_SUPPORTED;
        else
            Status = NtCreateFile(&Handle, A[1], &Object, &Io, PTR32(A[4]), A[5], A[6],
                                  A[7], A[8], PTR32(A[9]), A[10]);
        Out[0] = Io.Status;
        Out[1] = (ULONG)Io.Information;
    }
    if (Buffer) RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
    if (NT_SUCCESS(Status))
        *(PULONG)PTR32(A[0]) = HandleToUlong(Handle);
    return Status;
}

static NTSTATUS
QueryProcess(PULONG A)
{
    PROCESS_BASIC_INFORMATION Basic;
    PULONG Out = PTR32(A[2]);
    ULONG_PTR Wow;
    NTSTATUS Status;
    HANDLE Process = HANDLE32(A[0]);

    if (A[1] != ProcessBasicInformation && A[1] != ProcessWow64Information)
        return STATUS_INVALID_INFO_CLASS;
    if (A[4]) *(PULONG)PTR32(A[4]) = A[1] == ProcessBasicInformation ? 24 : 4;
    if (A[3] != (A[1] == ProcessBasicInformation ? 24 : 4))
        return STATUS_INFO_LENGTH_MISMATCH;
    Status = NtQueryInformationProcess(Process, ProcessWow64Information, &Wow, sizeof(Wow), NULL);
    if (!NT_SUCCESS(Status)) return Status;
    if (A[1] == ProcessWow64Information)
    {
        Out[0] = (ULONG)Wow;
        return STATUS_SUCCESS;
    }
    Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (NT_SUCCESS(Status))
    {
        Out[0] = Basic.ExitStatus;
        Out[1] = (ULONG)Wow;
        Out[2] = (ULONG)Basic.AffinityMask;
        Out[3] = Basic.BasePriority;
        Out[4] = (ULONG)Basic.UniqueProcessId;
        Out[5] = (ULONG)Basic.InheritedFromUniqueProcessId;
    }
    return Status;
}

NTSTATUS NTAPI
Wow64SystemServiceEx(PCSTR Name, PULONG A)
{
    NTSTATUS Status;
    HANDLE Handle = HANDLE32(A[0]);

    if (!strcmp(Name, "NtClose")) return NtClose(Handle);
    if (!strcmp(Name, "NtCreateFile")) return OpenObject(A, FALSE);
    if (!strcmp(Name, "NtOpenKey")) return OpenObject(A, TRUE);
    if (!strcmp(Name, "NtTerminateProcess")) return NtTerminateProcess(Handle, A[1]);
    if (!strcmp(Name, "NtWaitForSingleObject")) return NtWaitForSingleObject(Handle, (BOOLEAN)A[1], PTR32(A[2]));
    if (!strcmp(Name, "NtDelayExecution")) return NtDelayExecution((BOOLEAN)A[0], PTR32(A[1]));
    if (!strcmp(Name, "NtQueryInformationProcess")) return QueryProcess(A);
    if (!strcmp(Name, "NtQuerySystemInformation"))
    {
        SYSTEM_BASIC_INFORMATION Basic;
        PULONG Out = PTR32(A[1]);
        if (A[0] != SystemBasicInformation) return STATUS_INVALID_INFO_CLASS;
        if (A[3]) *(PULONG)PTR32(A[3]) = 44;
        if (A[2] != 44) return STATUS_INFO_LENGTH_MISMATCH;
        Status = NtQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL);
        if (NT_SUCCESS(Status))
        {
            RtlCopyMemory(Out, &Basic, 28);
            Out[7] = (ULONG)Basic.MinimumUserModeAddress;
            Out[8] = 0x7ffeffff;
            Out[9] = (ULONG)Basic.ActiveProcessorsAffinityMask;
            Out[10] = Basic.NumberOfProcessors;
        }
        return Status;
    }
    if (!strcmp(Name, "NtQueryValueKey"))
    {
        UNICODE_STRING Value;
        String32(PTR32(A[1]), &Value);
        return NtQueryValueKey(Handle, &Value, A[2], PTR32(A[3]), A[4], PTR32(A[5]));
    }
    if (!strcmp(Name, "NtReadFile") || !strcmp(Name, "NtWriteFile"))
    {
        IO_STATUS_BLOCK Io = {0};
        PULONG Out = PTR32(A[4]);
        if (A[1] || A[2] || A[3]) return STATUS_NOT_SUPPORTED;
        if (!strcmp(Name, "NtReadFile"))
            Status = NtReadFile(Handle, NULL, NULL, NULL, &Io, PTR32(A[5]), A[6], PTR32(A[7]), PTR32(A[8]));
        else
            Status = NtWriteFile(Handle, NULL, NULL, NULL, &Io, PTR32(A[5]), A[6], PTR32(A[7]), PTR32(A[8]));
        if (Status == STATUS_PENDING)
        {
            Status = NtWaitForSingleObject(Handle, FALSE, NULL);
            if (NT_SUCCESS(Status)) Status = Io.Status;
        }
        Out[0] = Io.Status;
        Out[1] = (ULONG)Io.Information;
        return Status;
    }
    if (!strcmp(Name, "NtAllocateVirtualMemory") || !strcmp(Name, "NtFreeVirtualMemory"))
    {
        BOOLEAN Allocate = !strcmp(Name, "NtAllocateVirtualMemory");
        PULONG Address = PTR32(A[1]), Length = PTR32(A[Allocate ? 3 : 2]);
        PVOID Base = PTR32(*Address);
        SIZE_T Size = *Length;
        if (Allocate)
            Status = NtAllocateVirtualMemory(Handle, &Base, sizeof(PVOID) == 8 ? 32 : 0, &Size, A[4], A[5]);
        else
            Status = NtFreeVirtualMemory(Handle, &Base, &Size, A[3]);
        if (NT_SUCCESS(Status))
        {
            *Address = PtrToUlong(Base);
            *Length = (ULONG)Size;
        }
        return Status;
    }
    return STATUS_INVALID_SYSTEM_SERVICE;
}
