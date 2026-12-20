/*
 * PROJECT:     ReactOS NT User-Mode Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native emulator DLL startup
 */

#include <ntdll.h>

/* LdrLoadDll expects a DOS name. The kernel has already selected and
 * validated the rule and captured its absolute NT path. */
static NTSTATUS
LdrpLoadEmulator(PUNICODE_STRING Path, PVOID *Base)
{
    UNICODE_STRING DosPrefix = RTL_CONSTANT_STRING(L"\\??\\");
    UNICODE_STRING SystemRoot = RTL_CONSTANT_STRING(L"\\SystemRoot\\");
    UNICODE_STRING GlobalRoot = RTL_CONSTANT_STRING(L"\\\\?\\GLOBALROOT");
    UNICODE_STRING Name, Prefix, Suffix = *Path;
    NTSTATUS Status;
    ULONG Size;

    if (RtlPrefixUnicodeString(&DosPrefix, Path, TRUE))
    {
        Suffix.Buffer += DosPrefix.Length / sizeof(WCHAR);
        Suffix.Length -= DosPrefix.Length;
        Suffix.MaximumLength -= DosPrefix.Length;
        return LdrLoadDll(NULL, NULL, &Suffix, Base);
    }
    if (RtlPrefixUnicodeString(&SystemRoot, Path, TRUE))
    {
        RtlInitUnicodeString(&Prefix, SharedUserData->NtSystemRoot);
        Suffix.Buffer += SystemRoot.Length / sizeof(WCHAR) - 1;
        Suffix.Length -= SystemRoot.Length - sizeof(WCHAR);
    }
    else
        Prefix = GlobalRoot;
    Size = Prefix.Length + Suffix.Length + sizeof(WCHAR);
    if (Size > UNICODE_STRING_MAX_BYTES)
        return STATUS_NAME_TOO_LONG;
    Name.Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Name.Buffer)
        return STATUS_NO_MEMORY;
    Name.MaximumLength = Size;
    RtlCopyUnicodeString(&Name, &Prefix);
    RtlAppendUnicodeStringToString(&Name, &Suffix);
    Status = LdrLoadDll(NULL, NULL, &Name, Base);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Name.Buffer);
    return Status;
}

NTSTATUS
LdrpRunEmulator(PNT_EMULATOR_STARTUP Startup)
{
    ANSI_STRING Name = RTL_CONSTANT_STRING("NtEmulatorEntry");
    PNT_EMULATOR_INFO Info = &Startup->Info;
    PVOID Entry;
    NTSTATUS Status;

    Status = LdrpLoadEmulator(&Startup->DllPath, &Info->EmulatorBase);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LdrGetProcedureAddress(Info->EmulatorBase, &Name, 0, &Entry);
    if (!NT_SUCCESS(Status))
        return Status;
    return ((PNT_EMULATOR_ENTRY)Entry)(Info);
}
