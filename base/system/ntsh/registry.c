/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native registry access
 */

#include "ntsh.h"

NTSTATUS
OpenRegistryKey(PHANDLE Key, PCWSTR Path, ACCESS_MASK Access, BOOLEAN Create)
{
    PWSTR Expanded = NULL;
    UNICODE_STRING Name, User;
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    if (!_wcsnicmp(Path, L"HKLM", 4) && (!Path[4] || Path[4] == L'\\'))
        Expanded = Join(L"\\Registry\\Machine", L"", Path + 4);
    else if (!_wcsnicmp(Path, L"HKU", 3) && (!Path[3] || Path[3] == L'\\'))
        Expanded = Join(L"\\Registry\\User", L"", Path + 3);
    else if (!_wcsnicmp(Path, L"HKCU", 4) && (!Path[4] || Path[4] == L'\\'))
    {
        Status = RtlFormatCurrentUserKeyPath(&User);
        if (!NT_SUCCESS(Status))
            return Status;
        Expanded = Join(User.Buffer, L"", Path + 4);
        RtlFreeUnicodeString(&User);
    }
    else if (*Path != L'\\')
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (!Expanded && *Path != L'\\')
        return STATUS_NO_MEMORY;

    Status = RtlInitUnicodeStringEx(&Name, Expanded ? Expanded : Path);
    if (NT_SUCCESS(Status))
    {
        InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (Create)
            Status = NtCreateKey(Key, Access, &Attributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
        else
            Status = NtOpenKey(Key, Access, &Attributes);
    }
    Free(Expanded);
    return Status;
}

static NTSTATUS
ShowValue(HANDLE Output, PKEY_VALUE_FULL_INFORMATION Value)
{
    PUCHAR Data = Value->DataLength ? (PUCHAR)Value + Value->DataOffset : NULL;
    ULONG Index, Length = Value->DataLength;
    NTSTATUS Status;
    ULONG Number;
    PWSTR Text;

    Status = Print(Output, L"  %.*s  ", (INT)(Value->NameLength / sizeof(WCHAR)), Value->Name);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Value->Type == REG_DWORD && Length == sizeof(Number))
    {
        RtlCopyMemory(&Number, Data, sizeof(Number));
        return Print(Output, L"REG_DWORD  0x%08lx\r\n", Number);
    }
    if (Value->Type == REG_SZ || Value->Type == REG_EXPAND_SZ || Value->Type == REG_MULTI_SZ)
    {
        Text = (PWSTR)Data;
        Length /= sizeof(WCHAR);
        while (Length && !Text[Length - 1])
            --Length;
        for (Index = 0; Index < Length; ++Index)
        {
            if (!Text[Index])
                Text[Index] = L';';
        }
        Status = Print(
            Output, L"%s  ",
            Value->Type == REG_SZ         ? L"REG_SZ"
            : Value->Type == REG_MULTI_SZ ? L"REG_MULTI_SZ"
                                          : L"REG_EXPAND_SZ");
        if (NT_SUCCESS(Status) && Length)
            Status = WriteText(Output, Text, Length);
    }
    else
    {
        Status = Print(Output, L"Type %lu ", Value->Type);
        for (Index = 0; Index < Length && NT_SUCCESS(Status); ++Index)
            Status = Print(Output, L" %02X", Data[Index]);
    }
    return NT_SUCCESS(Status) ? Print(Output, L"\r\n") : Status;
}

static NTSTATUS
QueryKey(HANDLE Output, HANDLE Key, PUNICODE_STRING ValueName, BOOLEAN Children)
{
    ULONG Size = 1024, Needed, Index = 0;
    PVOID Buffer = Alloc(Size), Larger;
    PKEY_BASIC_INFORMATION Info;
    NTSTATUS Status;

    if (!Buffer)
        return STATUS_NO_MEMORY;
    for (;;)
    {
        if (Children)
            Status = NtEnumerateKey(Key, Index, KeyBasicInformation, Buffer, Size, &Needed);
        else if (ValueName)
            Status = NtQueryValueKey(Key, ValueName, KeyValueFullInformation, Buffer, Size, &Needed);
        else
            Status = NtEnumerateValueKey(Key, Index, KeyValueFullInformation, Buffer, Size, &Needed);
        if (Status == STATUS_BUFFER_TOO_SMALL || Status == STATUS_BUFFER_OVERFLOW)
        {
            Size = Needed;
            Larger = Grow(Buffer, Size);
            if (!Larger)
            {
                Status = STATUS_NO_MEMORY;
                break;
            }
            Buffer = Larger;
            continue;
        }
        if (!NT_SUCCESS(Status))
            break;
        if (Children)
        {
            Info = Buffer;
            Status = Print(Output, L"  %.*s\\\r\n", (INT)(Info->NameLength / sizeof(WCHAR)), Info->Name);
        }
        else
            Status = ShowValue(Output, Buffer);
        if (!NT_SUCCESS(Status) || ValueName)
            break;
        ++Index;
    }
    Free(Buffer);
    return Status == STATUS_NO_MORE_ENTRIES ? STATUS_SUCCESS : Status;
}

static NTSTATUS
SetValue(HANDLE Key, PUNICODE_STRING Name, PCWSTR Type, PWSTR Data)
{
    ULONG Value, Length, Index;
    NTSTATUS Status;

    if (Equal(Type, L"dword"))
    {
        Status = Number(Data, &Value);
        if (!NT_SUCCESS(Status))
            return Status;
        return NtSetValueKey(Key, Name, 0, REG_DWORD, &Value, sizeof(Value));
    }
    Length = (ULONG)wcslen(Data);
    if (Equal(Type, L"binary"))
    {
        PCWSTR Digits = L"0123456789ABCDEF", Digit;
        PUCHAR Bytes = (PUCHAR)Data;
        if (Length & 1)
            return STATUS_INVALID_PARAMETER;
        for (Index = 0; Index < Length; ++Index)
        {
            Digit = wcschr(Digits, RtlUpcaseUnicodeChar(Data[Index]));
            if (!Digit)
                return STATUS_INVALID_PARAMETER;
            if (Index & 1)
                Bytes[Index / 2] |= (UCHAR)(Digit - Digits);
            else
                Bytes[Index / 2] = (UCHAR)((Digit - Digits) << 4);
        }
        return NtSetValueKey(Key, Name, 0, REG_BINARY, Bytes, Length / 2);
    }
    if (Equal(Type, L"sz") || Equal(Type, L"expand"))
        return NtSetValueKey(
            Key, Name, 0, Equal(Type, L"sz") ? REG_SZ : REG_EXPAND_SZ, Data, (Length + 1) * sizeof(WCHAR));
    return STATUS_INVALID_PARAMETER;
}

NTSTATUS
RegistryCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    HANDLE Key;
    UNICODE_STRING Name;
    ACCESS_MASK Access;
    BOOLEAN Create;
    NTSTATUS Status;

    if (Count < 3)
        return STATUS_INVALID_PARAMETER;
    Create = Equal(Args[1], L"create");
    if (Create && Count == 3)
        Access = KEY_QUERY_VALUE;
    else if (Equal(Args[1], L"query") && Count <= 4)
        Access = Count == 3 ? KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS : KEY_QUERY_VALUE;
    else if (Equal(Args[1], L"set") && Count == 6)
        Access = KEY_SET_VALUE;
    else if (Equal(Args[1], L"delete") && Count <= 4)
        Access = Count == 3 ? DELETE : KEY_SET_VALUE;
    else
        return STATUS_INVALID_PARAMETER;
    Status = OpenRegistryKey(&Key, Args[2], Access, Create);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Count >= 4)
        RtlInitUnicodeString(&Name, Args[3]);
    if (Equal(Args[1], L"query"))
    {
        if (Count == 3)
            Status = QueryKey(Io->Output, Key, NULL, TRUE);
        if (NT_SUCCESS(Status))
            Status = QueryKey(Io->Output, Key, Count == 4 ? &Name : NULL, FALSE);
    }
    else if (Equal(Args[1], L"delete"))
        Status = Count == 3 ? NtDeleteKey(Key) : NtDeleteValueKey(Key, &Name);
    else if (Equal(Args[1], L"set"))
        Status = SetValue(Key, &Name, Args[4], Args[5]);
    NtClose(Key);
    return Status;
}
