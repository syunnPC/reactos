/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Unix root directory and SID mappings
 */

#include <rtl.h>
#include <ndk/cmfuncs.h>
#include <reactos/unix.h>

#define UNIX_KEY_PREFIX L"\\Registry\\Machine\\Software\\ReactOS\\"

static NTSTATUS
RtlpReadUnixValue(PCWSTR Subsystem, PCWSTR Suffix, PUNICODE_STRING Name, PKEY_VALUE_PARTIAL_INFORMATION *Result)
{
    /* A single registry key component is at most 255 characters. */
    WCHAR Buffer[RTL_NUMBER_OF(UNIX_KEY_PREFIX) + 255 + 4];
    UNICODE_STRING Path;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Key;
    PKEY_VALUE_PARTIAL_INFORMATION Value;
    NTSTATUS Status;
    ULONG Size;

    RtlInitEmptyUnicodeString(&Path, Buffer, sizeof(Buffer));
    RtlAppendUnicodeToString(&Path, UNIX_KEY_PREFIX);
    Status = RtlAppendUnicodeToString(&Path, Subsystem);
    if (NT_SUCCESS(Status))
        Status = RtlAppendUnicodeToString(&Path, Suffix);
    if (!NT_SUCCESS(Status))
        return Status;

    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = ZwOpenKey(&Key, KEY_QUERY_VALUE, &Attributes);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ZwQueryValueKey(Key, Name, KeyValuePartialInformation, NULL, 0, &Size);
    if (Status == STATUS_BUFFER_TOO_SMALL || Status == STATUS_BUFFER_OVERFLOW)
    {
        Value = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (Value)
        {
            Status = ZwQueryValueKey(Key, Name, KeyValuePartialInformation, Value, Size, &Size);
            if (NT_SUCCESS(Status))
                *Result = Value;
            else
                RtlFreeHeap(RtlGetProcessHeap(), 0, Value);
        }
        else
        {
            Status = STATUS_NO_MEMORY;
        }
    }
    ZwClose(Key);
    return Status;
}

static NTSTATUS
RtlpQueryUnixValue(PCWSTR Subsystem, PCWSTR Suffix, PUNICODE_STRING Name, PKEY_VALUE_PARTIAL_INFORMATION *Result)
{
    NTSTATUS Status;

    if (Subsystem)
    {
        if (!*Subsystem || wcschr(Subsystem, L'\\'))
            return STATUS_INVALID_PARAMETER;
        Status = RtlpReadUnixValue(Subsystem, Suffix, Name, Result);
        if (Status != STATUS_OBJECT_NAME_NOT_FOUND && Status != STATUS_OBJECT_PATH_NOT_FOUND)
            return Status;
    }

    Status = RtlpReadUnixValue(L"Unix", Suffix, Name, Result);
    if (Status == STATUS_OBJECT_PATH_NOT_FOUND)
        Status = STATUS_OBJECT_NAME_NOT_FOUND;
    return Status;
}

static NTSTATUS
RtlpConfiguredRoot(PCWSTR Subsystem, PUNICODE_STRING Root)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"Root");
    PKEY_VALUE_PARTIAL_INFORMATION Value;
    WCHAR Drive[] = L"C:\\";
    PWSTR Path;
    ULONG Length;
    NTSTATUS Status;

    Status = RtlpQueryUnixValue(Subsystem, L"", &Name, &Value);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        Drive[0] = SharedUserData->NtSystemRoot[0];
        return RtlCreateUnicodeString(Root, Drive) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    }
    if (!NT_SUCCESS(Status))
        return Status;

    Path = (PWSTR)Value->Data;
    Length = Value->DataLength / sizeof(WCHAR);
    if (Value->Type != REG_SZ || Length < 4 || Value->DataLength > UNICODE_STRING_MAX_BYTES ||
        Value->DataLength % sizeof(WCHAR) || Path[Length - 1] || wcslen(Path) != Length - 1 ||
        RtlDetermineDosPathNameType_U(Path) != RtlPathTypeDriveAbsolute)
        Status = STATUS_OBJECT_PATH_SYNTAX_BAD;
    else if (!RtlCreateUnicodeString(Root, Path))
        Status = STATUS_NO_MEMORY;
    RtlFreeHeap(RtlGetProcessHeap(), 0, Value);
    return Status;
}

/* Resolve the same tree before PT_INTERP and again when lxabi mounts /. */
static BOOLEAN
RtlpLinuxTree(PCWSTR Root)
{
    static PCWSTR const Files[] = {L"bin\\sh", L"usr\\bin\\weston"};
    WCHAR Buffer[MAX_PATH + 24];
    FILE_BASIC_INFORMATION Info;
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name;
    ULONG i;

    if (RtlDetermineDosPathNameType_U(Root) != RtlPathTypeDriveAbsolute || wcslen(Root) >= MAX_PATH)
        return FALSE;
    for (i = 0; i < RTL_NUMBER_OF(Files); ++i)
    {
        wcscpy(Buffer, L"\\??\\");
        wcscat(Buffer, Root);
        if (Buffer[wcslen(Buffer) - 1] != L'\\')
            wcscat(Buffer, L"\\");
        wcscat(Buffer, Files[i]);
        RtlInitUnicodeString(&Name, Buffer);
        InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (!NT_SUCCESS(ZwQueryAttributesFile(&Attributes, &Info)) || (Info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            return FALSE;
    }
    return TRUE;
}

static NTSTATUS
RtlpLinuxRoot(PUNICODE_STRING Root)
{
    UNICODE_STRING Variable = RTL_CONSTANT_STRING(L"LX_ROOTFS"), Value, Configured = {0};
    WCHAR Buffer[MAX_PATH], Drive[] = L"?:\\";
    NTSTATUS Status;

    RtlInitEmptyUnicodeString(&Value, Buffer, sizeof(Buffer) - sizeof(WCHAR));
    if (NT_SUCCESS(RtlQueryEnvironmentVariable_U(NULL, &Variable, &Value)))
    {
        Buffer[Value.Length / sizeof(WCHAR)] = 0;
        if (RtlpLinuxTree(Buffer))
            return RtlCreateUnicodeString(Root, Buffer) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    }
    Status = RtlpConfiguredRoot(L"Linux", &Configured);
    if (!NT_SUCCESS(Status) || !RtlpLinuxTree(Configured.Buffer))
    {
        Drive[0] = SharedUserData->NtSystemRoot[0];
        if (!RtlpLinuxTree(Drive))
        {
            for (Drive[0] = L'C'; Drive[0] <= L'Z'; ++Drive[0])
                if (Drive[0] != SharedUserData->NtSystemRoot[0] && RtlpLinuxTree(Drive))
                    break;
        }
        if (Drive[0] <= L'Z')
        {
            RtlFreeUnicodeString(&Configured);
            return RtlCreateUnicodeString(Root, Drive) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
        }
    }
    /* A minimal Linux installation need not contain a graphical shell. */
    if (NT_SUCCESS(Status))
        *Root = Configured;
    return Status;
}

NTSTATUS
NTAPI
RtlQueryUnixRoot(PCWSTR Subsystem, PUNICODE_STRING Root)
{
    NTSTATUS Status;
    ULONG Mode;

    if (!Subsystem || _wcsicmp(Subsystem, L"Linux"))
        return RtlpConfiguredRoot(Subsystem, Root);

    Mode = RtlGetThreadErrorMode();
    RtlSetThreadErrorMode(Mode | RTL_SEM_FAILCRITICALERRORS, NULL);
    Status = RtlpLinuxRoot(Root);
    RtlSetThreadErrorMode(Mode, NULL);
    return Status;
}

NTSTATUS
NTAPI
RtlQueryUnixId(PCWSTR Subsystem, PSID Sid, BOOLEAN Group, PULONG Id)
{
    SID System = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_LOCAL_SYSTEM_RID}};
    UNICODE_STRING Name;
    PKEY_VALUE_PARTIAL_INFORMATION Value;
    NTSTATUS Status;
    ULONG Number;

    if (!RtlValidSid(Sid))
        return STATUS_INVALID_SID;
    if (RtlEqualSid(Sid, &System))
    {
        *Id = 0;
        return STATUS_SUCCESS;
    }

    Status = RtlConvertSidToUnicodeString(&Name, Sid, TRUE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = RtlpQueryUnixValue(Subsystem, Group ? L"\\Gid" : L"\\Uid", &Name, &Value);
    RtlFreeUnicodeString(&Name);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        *Id = RTL_UNIX_UNMAPPED_ID;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(Status))
        return Status;

    if (Value->Type == REG_DWORD && Value->DataLength == sizeof(Number))
    {
        RtlCopyMemory(&Number, Value->Data, sizeof(Number));
        *Id = Number && Number != MAXULONG ? Number : RTL_UNIX_UNMAPPED_ID;
    }
    else
    {
        Status = STATUS_OBJECT_TYPE_MISMATCH;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Value);
    return Status;
}
