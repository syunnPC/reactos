/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Plug and Play device and resource inspection
 */

#include "ntsh.h"
#include <cfg.h>
#include <regstr.h>

typedef struct _PNP_QUERY
{
    HANDLE Output;
    ULONG Count;
    PWSTR *Args;
    BOOLEAN Verbose, Problems;
    ULONG Total, Shown;
} PNP_QUERY, *PPNP_QUERY;

static NTSTATUS
OpenSubKey(HANDLE Parent, PCWSTR Path, ACCESS_MASK Access, PHANDLE Key)
{
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name;
    NTSTATUS Status;

    Status = RtlInitUnicodeStringEx(&Name, Path);
    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, Parent, NULL);
    return NtOpenKey(Key, Access, &Attributes);
}

static NTSTATUS
ReadValue(HANDLE Key, PCWSTR Value, ULONG Type, PKEY_VALUE_PARTIAL_INFORMATION *Result)
{
    UNICODE_STRING Name;
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    ULONG Size;
    NTSTATUS Status;

    RtlInitUnicodeString(&Name, Value);
    Status = NtQueryValueKey(Key, &Name, KeyValuePartialInformation, NULL, 0, &Size);
    if (Status != STATUS_BUFFER_TOO_SMALL && Status != STATUS_BUFFER_OVERFLOW)
        return Status;

    /* Allow for a missing terminator in registry strings. */
    if (Size > MAXULONG - sizeof(WCHAR))
        return STATUS_NO_MEMORY;
    Info = Alloc(Size + sizeof(WCHAR));
    if (!Info)
        return STATUS_NO_MEMORY;
    Status = NtQueryValueKey(Key, &Name, KeyValuePartialInformation, Info, Size, &Size);
    if (NT_SUCCESS(Status) && (Info->Type != Type || (Type != REG_RESOURCE_LIST && Info->DataLength % sizeof(WCHAR))))
        Status = STATUS_OBJECT_TYPE_MISMATCH;
    if (NT_SUCCESS(Status))
        *Result = Info;
    else
        Free(Info);
    return Status;
}

static VOID
ReadIrq(HANDLE Instance, PCWSTR Path, PCWSTR Value, PWSTR Irq, SIZE_T Capacity)
{
    HANDLE Key;
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    PCM_RESOURCE_LIST List;
    PCM_PARTIAL_RESOURCE_LIST Partial;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Index, Offset = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors);
    NTSTATUS Status;

    if (!NT_SUCCESS(OpenSubKey(Instance, Path, KEY_QUERY_VALUE, &Key)))
        return;
    Status = ReadValue(Key, Value, REG_RESOURCE_LIST, &Info);
    NtClose(Key);
    if (!NT_SUCCESS(Status))
        return;

    List = (PCM_RESOURCE_LIST)Info->Data;
    if (Info->DataLength < Offset || List->Count != 1)
        goto Done;
    Partial = &List->List[0].PartialResourceList;
    if (Partial->Count > (Info->DataLength - Offset) / sizeof(*Descriptor))
        goto Done;

    /* Distinguish a missing interrupt from unavailable resource data. */
    wcscpy(Irq, L"-");
    for (Index = 0; Index < Partial->Count; ++Index)
    {
        Descriptor = &Partial->PartialDescriptors[Index];
        if (Descriptor->Type != CmResourceTypeInterrupt)
            continue;
        if (Descriptor->Flags & CM_RESOURCE_INTERRUPT_MESSAGE)
            wcscpy(Irq, L"MSI");
        else
            _snwprintf(Irq, Capacity, L"%lu", Descriptor->u.Interrupt.Vector);
        break;
    }

Done:
    Free(Info);
}

static BOOLEAN
Matches(PPNP_QUERY Query, PCWSTR Text)
{
    ULONG Index;
    SIZE_T Length;
    PCWSTR Position;

    for (Index = 0; Index < Query->Count; ++Index)
    {
        Length = wcslen(Query->Args[Index]);
        for (Position = Text; *Position; ++Position)
            if (!_wcsnicmp(Position, Query->Args[Index], Length))
                return TRUE;
    }
    return FALSE;
}

static NTSTATUS
ShowInstance(PPNP_QUERY Query, HANDLE Key, PCWSTR Path)
{
    static const WCHAR ClassPrefix[] = L"PCI\\CC_";
    const SIZE_T PrefixLength = ARRAYSIZE(ClassPrefix) - 1;
    PKEY_VALUE_PARTIAL_INFORMATION Ids[2] = {NULL, NULL}, Service = NULL;
    PLUGPLAY_CONTROL_STATUS_DATA Data = {0};
    PCWSTR Class = L"-", Driver = L"-", Id, End, State;
    WCHAR Boot[12] = L"?", Allocated[12] = L"?", ShortId[26];
    SIZE_T Length = wcslen(Path);
    NTSTATUS Status, DeviceStatus;
    BOOLEAN Match;
    ULONG Index;

    ++Query->Total;
    Match = !Query->Count || Matches(Query, Path);
    Status = ReadValue(Key, L"Service", REG_SZ, &Service);
    if (NT_SUCCESS(Status))
    {
        Driver = (PCWSTR)Service->Data;
        Match |= Matches(Query, Driver);
    }
    else if (Status == STATUS_OBJECT_TYPE_MISMATCH)
        Driver = L"?";
    else if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;

    for (Index = 0; Index < ARRAYSIZE(Ids); ++Index)
    {
        Status = ReadValue(Key, Index ? L"CompatibleIDs" : L"HardwareID", REG_MULTI_SZ, &Ids[Index]);
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_TYPE_MISMATCH)
            continue;
        if (!NT_SUCCESS(Status))
            goto Done;
        End = (PCWSTR)Ids[Index]->Data + Ids[Index]->DataLength / sizeof(WCHAR);
        for (Id = (PCWSTR)Ids[Index]->Data; Id < End && *Id; Id += wcslen(Id) + 1)
        {
            Match |= Matches(Query, Id);
            if (wcslen(Id) == PrefixLength + 6 && !_wcsnicmp(Id, ClassPrefix, PrefixLength))
                Class = Id + PrefixLength;
        }
    }

    Status = STATUS_SUCCESS;
    if (!Match)
        goto Done;
    Status = RtlInitUnicodeStringEx(&Data.DeviceInstance, Path);
    if (!NT_SUCCESS(Status))
        goto Done;
    Data.Operation = PNP_GET_DEVICE_STATUS;
    DeviceStatus = NtPlugPlayControl(PlugPlayControlDeviceStatus, &Data, sizeof(Data));
    if (Query->Problems && NT_SUCCESS(DeviceStatus) && !Data.DeviceProblem && !(Data.DeviceStatus & DN_HAS_PROBLEM))
        goto Done;

    ++Query->Shown;
    if (Length >= ARRAYSIZE(ShortId))
        _snwprintf(ShortId, ARRAYSIZE(ShortId), L"%.21s~%s", Path, Path + Length - 3);
    else
        wcscpy(ShortId, Path);
    ReadIrq(Key, L"LogConf", L"BootConfig", Boot, ARRAYSIZE(Boot));
    ReadIrq(Key, L"Control", L"AllocConfig", Allocated, ARRAYSIZE(Allocated));
    if (NT_SUCCESS(DeviceStatus))
    {
        State = Data.DeviceStatus & DN_STARTED ? L"started" : L"inactive";
        Status = Print(
            Query->Output, L"%-25s %-6s %-12s %-8s %4lu %7s %5s\r\n", ShortId, Class, Driver, State, Data.DeviceProblem,
            Boot, Allocated);
    }
    else
    {
        Status = Print(
            Query->Output, L"%-25s %-6s %-12s ?  0x%08lx %7s %5s\r\n", ShortId, Class, Driver, DeviceStatus, Boot,
            Allocated);
    }

    if (Query->Verbose && NT_SUCCESS(Status))
    {
        Status = Print(Query->Output, L"  Instance: %s\r\n", Path);
        for (Index = 0; Index < ARRAYSIZE(Ids) && NT_SUCCESS(Status); ++Index)
        {
            if (!Ids[Index])
                continue;
            End = (PCWSTR)Ids[Index]->Data + Ids[Index]->DataLength / sizeof(WCHAR);
            for (Id = (PCWSTR)Ids[Index]->Data; Id < End && *Id && NT_SUCCESS(Status); Id += wcslen(Id) + 1)
                Status = Print(Query->Output, L"  %s: %s\r\n", Index ? L"Compatible" : L"Hardware", Id);
        }
    }
Done:
    Free(Service);
    Free(Ids[0]);
    Free(Ids[1]);
    return Status;
}

static NTSTATUS
EnumerateDevices(PPNP_QUERY Query, HANDLE Key, PCWSTR Path, ULONG Depth)
{
    ULONG Index = 0, Size = 256, Needed;
    PKEY_BASIC_INFORMATION Info = Alloc(Size + sizeof(WCHAR)), Larger;
    NTSTATUS Status;
    HANDLE Child;
    PWSTR Name;

    if (!Info)
        return STATUS_NO_MEMORY;
    for (;;)
    {
        Status = NtEnumerateKey(Key, Index, KeyBasicInformation, Info, Size, &Needed);
        if (Status == STATUS_BUFFER_TOO_SMALL || Status == STATUS_BUFFER_OVERFLOW)
        {
            if (Needed > MAXULONG - sizeof(WCHAR))
            {
                Status = STATUS_NO_MEMORY;
                break;
            }
            Size = Needed;
            Larger = Grow(Info, Size + sizeof(WCHAR));
            if (!Larger)
            {
                Status = STATUS_NO_MEMORY;
                break;
            }
            Info = Larger;
            continue;
        }
        if (!NT_SUCCESS(Status))
            break;
        Info->Name[Info->NameLength / sizeof(WCHAR)] = 0;
        Name = Join(Path, Depth ? L"\\" : L"", Info->Name);
        if (!Name)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }
        /* Enum is organized by enumerator, device ID and instance ID. */
        Status = OpenSubKey(Key, Info->Name, Depth == 2 ? KEY_QUERY_VALUE : KEY_ENUMERATE_SUB_KEYS, &Child);
        if (NT_SUCCESS(Status))
        {
            Status = Depth == 2 ? ShowInstance(Query, Child, Name) : EnumerateDevices(Query, Child, Name, Depth + 1);
            NtClose(Child);
        }
        Free(Name);
        if (!NT_SUCCESS(Status))
            break;
        ++Index;
    }
    Free(Info);
    return Status == STATUS_NO_MORE_ENTRIES ? STATUS_SUCCESS : Status;
}

NTSTATUS
PnpCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    PNP_QUERY Query = {0};
    NTSTATUS Status;
    HANDLE Key;
    ULONG Index;

    for (Index = 1; Index < Count && Args[Index][0] == L'/'; ++Index)
    {
        if (Equal(Args[Index], L"/v"))
            Query.Verbose = TRUE;
        else if (Equal(Args[Index], L"/problems"))
            Query.Problems = TRUE;
        else
            return STATUS_INVALID_PARAMETER;
    }
    Query.Output = Io->Output;
    Query.Count = Count - Index;
    Query.Args = Args + Index;
    Status = OpenRegistryKey(&Key, L"HKLM\\" REGSTR_PATH_SYSTEMENUM, KEY_ENUMERATE_SUB_KEYS, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = Print(Io->Output, L"Device ID                 PCI CC Service      State    Code BootIRQ   IRQ\r\n");
    if (NT_SUCCESS(Status))
        Status = EnumerateDevices(&Query, Key, L"", 0);
    NtClose(Key);
    if (NT_SUCCESS(Status))
        Status = Print(Io->Output, L"%lu/%lu devices\r\n", Query.Shown, Query.Total);
    return Status;
}
