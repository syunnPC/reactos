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
    BOOLEAN Verbose, Problems, Inactive, Unbound, Resources, Tree;
    ULONG Total, Shown;
} PNP_QUERY, *PPNP_QUERY;

typedef struct _PNP_BRANCH
{
    struct _PNP_BRANCH *Parent;
    PCWSTR Path;
    ULONG Indent;
    BOOLEAN Printed;
} PNP_BRANCH, *PPNP_BRANCH;

typedef struct _PNP_RESOURCES
{
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    NTSTATUS Status;
    WCHAR Irq[12];
} PNP_RESOURCES, *PPNP_RESOURCES;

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

    if (!Key)
        return STATUS_OBJECT_NAME_NOT_FOUND;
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

static NTSTATUS
PrintDescriptor(HANDLE Output, ULONG Indent, PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor)
{
    USHORT Flags = Descriptor->Flags;
    ULONGLONG Start, Length;
    PCWSTR Kind, Share = L"";

    switch (Descriptor->ShareDisposition)
    {
        case CmResourceShareShared:
            Share = L" shared";
            break;
        case CmResourceShareDeviceExclusive:
            Share = L" device-exclusive";
            break;
        case CmResourceShareDriverExclusive:
            Share = L" driver-exclusive";
            break;
    }

    switch (Descriptor->Type)
    {
        case CmResourceTypePort:
        case CmResourceTypeMemory:
        case CmResourceTypeMemoryLarge:
            Kind = Descriptor->Type == CmResourceTypePort && (Flags & CM_RESOURCE_PORT_IO) ? L"I/O" : L"Memory";
            Start = Descriptor->u.Generic.Start.QuadPart;
            Length = Descriptor->u.Generic.Length;
            if (Descriptor->Type == CmResourceTypeMemoryLarge)
            {
                switch (Flags & CM_RESOURCE_MEMORY_LARGE)
                {
                    case CM_RESOURCE_MEMORY_LARGE_40:
                        Length <<= 8;
                        break;
                    case CM_RESOURCE_MEMORY_LARGE_48:
                        Length <<= 16;
                        break;
                    case CM_RESOURCE_MEMORY_LARGE_64:
                        Length <<= 32;
                        break;
                }
            }
            return Print(
                Output, L"%*s%s 0x%I64X length 0x%I64X%s flags 0x%04X\r\n", Indent, L"", Kind, Start, Length, Share,
                Flags);
        case CmResourceTypeInterrupt:
            /* Raw MSI descriptors overlay the high word of Level with MessageCount. */
            if (Flags & CM_RESOURCE_INTERRUPT_MESSAGE)
                return Print(
                    Output, L"%*sMSI messages %u affinity 0x%I64X%s\r\n", Indent, L"",
                    HIWORD(Descriptor->u.Interrupt.Level), (ULONGLONG)Descriptor->u.Interrupt.Affinity, Share);
            return Print(
                Output, L"%*sIRQ %lu level %lu %s%s affinity 0x%I64X\r\n", Indent, L"", Descriptor->u.Interrupt.Vector,
                Descriptor->u.Interrupt.Level, Flags & CM_RESOURCE_INTERRUPT_LATCHED ? L"edge" : L"level-sensitive",
                Share, (ULONGLONG)Descriptor->u.Interrupt.Affinity);
        case CmResourceTypeDma:
            return Print(
                Output, L"%*sDMA channel %lu port %lu%s flags 0x%04X\r\n", Indent, L"", Descriptor->u.Dma.Channel,
                Descriptor->u.Dma.Port, Share, Flags);
        case CmResourceTypeBusNumber:
            return Print(
                Output, L"%*sBus number %lu length %lu%s\r\n", Indent, L"", Descriptor->u.BusNumber.Start,
                Descriptor->u.BusNumber.Length, Share);
        case CmResourceTypeDeviceSpecific:
            return Print(
                Output, L"%*sDevice-specific data: %lu bytes\r\n", Indent, L"",
                Descriptor->u.DeviceSpecificData.DataSize);
        default:
            return Print(
                Output, L"%*sType %u flags 0x%04X data %08lX %08lX %08lX%s\r\n", Indent, L"", Descriptor->Type, Flags,
                Descriptor->u.DevicePrivate.Data[0], Descriptor->u.DevicePrivate.Data[1],
                Descriptor->u.DevicePrivate.Data[2], Share);
    }
}

/* Validate and summarize before printing the device row, then reuse the same snapshot for details. */
static NTSTATUS
WalkResources(PPNP_RESOURCES Resources, HANDLE Output, PCWSTR Label, ULONG Indent)
{
    PCM_RESOURCE_LIST List = (PCM_RESOURCE_LIST)Resources->Info->Data;
    PCM_FULL_RESOURCE_DESCRIPTOR Full;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor, FirstIrq = NULL;
    ULONG Size = Resources->Info->DataLength;
    ULONG Header = FIELD_OFFSET(CM_FULL_RESOURCE_DESCRIPTOR, PartialResourceList.PartialDescriptors);
    ULONG Index, Part, Extra, Interrupts = 0;
    NTSTATUS Status;

    if (Size < FIELD_OFFSET(CM_RESOURCE_LIST, List))
        return STATUS_DATA_ERROR;
    Size -= FIELD_OFFSET(CM_RESOURCE_LIST, List);
    Full = List->List;
    if (Label && !List->Count)
        return Print(Output, L"%*s%s: none\r\n", Indent, L"", Label);
    for (Index = 0; Index < List->Count; ++Index)
    {
        if (Size < Header)
            return STATUS_DATA_ERROR;
        Size -= Header;
        if (Label)
        {
            Status = Print(
                Output, L"%*s%s: bus %lu interface %d (%lu descriptors)\r\n", Indent, L"", Label, Full->BusNumber,
                Full->InterfaceType, Full->PartialResourceList.Count);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        Descriptor = Full->PartialResourceList.PartialDescriptors;
        for (Part = 0; Part < Full->PartialResourceList.Count; ++Part)
        {
            if (Size < sizeof(*Descriptor))
                return STATUS_DATA_ERROR;
            Size -= sizeof(*Descriptor);
            Extra = Descriptor->Type == CmResourceTypeDeviceSpecific ? Descriptor->u.DeviceSpecificData.DataSize : 0;
            if (Extra > Size)
                return STATUS_DATA_ERROR;
            if (Label)
            {
                Status = PrintDescriptor(Output, Indent + 2, Descriptor);
                if (!NT_SUCCESS(Status))
                    return Status;
            }
            else if (Descriptor->Type == CmResourceTypeInterrupt)
            {
                if (!FirstIrq)
                    FirstIrq = Descriptor;
                ++Interrupts;
            }
            Size -= Extra;
            Descriptor = (PCM_PARTIAL_RESOURCE_DESCRIPTOR)((PUCHAR)(Descriptor + 1) + Extra);
        }
        Full = (PCM_FULL_RESOURCE_DESCRIPTOR)Descriptor;
    }
    if (Label)
        return STATUS_SUCCESS;
    if (!FirstIrq)
        wcscpy(Resources->Irq, L"-");
    else if (FirstIrq->Flags & CM_RESOURCE_INTERRUPT_MESSAGE)
        wcscpy(Resources->Irq, L"MSI");
    else
        _snwprintf(Resources->Irq, ARRAYSIZE(Resources->Irq), L"%lu", FirstIrq->u.Interrupt.Vector);
    if (Interrupts > 1)
        wcscat(Resources->Irq, L"+");
    return STATUS_SUCCESS;
}

static VOID
ReadResources(HANDLE Instance, PCWSTR Path, PCWSTR Value, PPNP_RESOURCES Resources)
{
    HANDLE Key;
    NTSTATUS Status;

    Status = Instance ? OpenSubKey(Instance, Path, KEY_QUERY_VALUE, &Key) : STATUS_OBJECT_NAME_NOT_FOUND;
    if (NT_SUCCESS(Status))
    {
        Status = ReadValue(Key, Value, REG_RESOURCE_LIST, &Resources->Info);
        NtClose(Key);
        if (NT_SUCCESS(Status))
            Status = WalkResources(Resources, NULL, NULL, 0);
    }
    Resources->Status = Status;
    if (!NT_SUCCESS(Status))
        wcscpy(Resources->Irq, L"?");
}

static NTSTATUS
ShowResources(PPNP_RESOURCES Resources, HANDLE Output, PCWSTR Label, ULONG Indent)
{
    NTSTATUS Status = Resources->Status;

    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND)
        return Print(Output, L"%*s%s: unavailable\r\n", Indent, L"", Label);
    if (Status == STATUS_DATA_ERROR || Status == STATUS_OBJECT_TYPE_MISMATCH)
        return Print(Output, L"%*s%s: invalid\r\n", Indent, L"", Label);
    if (!NT_SUCCESS(Status))
        return Print(Output, L"%*s%s: 0x%08lx\r\n", Indent, L"", Label, Status);
    return WalkResources(Resources, Output, Label, Indent);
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
ShowAncestors(HANDLE Output, PPNP_BRANCH Branch)
{
    NTSTATUS Status;

    if (!Branch || Branch->Printed)
        return STATUS_SUCCESS;
    Status = ShowAncestors(Output, Branch->Parent);
    if (!NT_SUCCESS(Status))
        return Status;
    Branch->Printed = TRUE;
    return Print(Output, L"%*s%s\r\n", Branch->Indent, L"", Branch->Path);
}

static NTSTATUS
ShowInstance(PPNP_QUERY Query, HANDLE Key, PCWSTR Path, PPNP_BRANCH Branch)
{
    static const WCHAR ClassPrefix[] = L"PCI\\CC_";
    const SIZE_T PrefixLength = ARRAYSIZE(ClassPrefix) - 1;
    PKEY_VALUE_PARTIAL_INFORMATION Ids[2] = {NULL, NULL}, Service = NULL;
    PLUGPLAY_CONTROL_STATUS_DATA Data = {0};
    PCWSTR Class = L"-", Driver = NULL, Id, End, State;
    PNP_RESOURCES Boot = {0}, Allocated = {0};
    WCHAR ShortId[26];
    SIZE_T Length = wcslen(Path);
    NTSTATUS Status, DeviceStatus;
    BOOLEAN Match;
    ULONG Index, Indent = Branch ? Branch->Indent : 0;

    ++Query->Total;
    Match = !Query->Count || Matches(Query, Path);
    Status = ReadValue(Key, L"Service", REG_SZ, &Service);
    if (NT_SUCCESS(Status) && *(PCWSTR)Service->Data)
    {
        Driver = (PCWSTR)Service->Data;
        Match |= Matches(Query, Driver);
    }
    else if (Status == STATUS_OBJECT_TYPE_MISMATCH)
        Driver = L"?";
    else if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;

    if (Query->Unbound && Driver)
    {
        Status = STATUS_SUCCESS;
        goto Done;
    }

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
    if (Query->Inactive && (!NT_SUCCESS(DeviceStatus) || (Data.DeviceStatus & DN_STARTED)))
        goto Done;
    if (Query->Problems && NT_SUCCESS(DeviceStatus) && !Data.DeviceProblem && !(Data.DeviceStatus & DN_HAS_PROBLEM))
        goto Done;

    ++Query->Shown;
    if (!Driver)
        Driver = L"-";
    ReadResources(Key, L"LogConf", L"BootConfig", &Boot);
    ReadResources(Key, L"Control", L"AllocConfig", &Allocated);
    State = Data.DeviceStatus & DN_STARTED ? L"started" : L"inactive";
    if (Branch)
    {
        Status = ShowAncestors(Query->Output, Branch);
        if (!NT_SUCCESS(Status))
            goto Done;
        if (NT_SUCCESS(DeviceStatus))
            Status = Print(
                Query->Output, L"%*s[%s %s %s code %lu BootIRQ %s IRQ %s]\r\n", Indent + 2, L"", Class, Driver, State,
                Data.DeviceProblem, Boot.Irq, Allocated.Irq);
        else
            Status = Print(
                Query->Output, L"%*s[%s %s ? 0x%08lx BootIRQ %s IRQ %s]\r\n", Indent + 2, L"", Class, Driver,
                DeviceStatus, Boot.Irq, Allocated.Irq);
    }
    else
    {
        if (Length >= ARRAYSIZE(ShortId))
            _snwprintf(ShortId, ARRAYSIZE(ShortId), L"%.21s~%s", Path, Path + Length - 3);
        else
            wcscpy(ShortId, Path);
        if (NT_SUCCESS(DeviceStatus))
            Status = Print(
                Query->Output, L"%-25s %-6s %-12s %-8s %4lu %7s %5s\r\n", ShortId, Class, Driver, State,
                Data.DeviceProblem, Boot.Irq, Allocated.Irq);
        else
            Status = Print(
                Query->Output, L"%-25s %-6s %-12s ?  0x%08lx %7s %5s\r\n", ShortId, Class, Driver, DeviceStatus,
                Boot.Irq, Allocated.Irq);
    }

    if (Query->Verbose && NT_SUCCESS(Status))
    {
        if (!Branch)
            Status = Print(Query->Output, L"  Instance: %s\r\n", Path);
        for (Index = 0; Index < ARRAYSIZE(Ids) && NT_SUCCESS(Status); ++Index)
        {
            if (!Ids[Index])
                continue;
            End = (PCWSTR)Ids[Index]->Data + Ids[Index]->DataLength / sizeof(WCHAR);
            for (Id = (PCWSTR)Ids[Index]->Data; Id < End && *Id && NT_SUCCESS(Status); Id += wcslen(Id) + 1)
                Status =
                    Print(Query->Output, L"%*s%s: %s\r\n", Indent + 2, L"", Index ? L"Compatible" : L"Hardware", Id);
        }
    }
    if (Query->Resources && NT_SUCCESS(Status))
    {
        Status = ShowResources(&Boot, Query->Output, L"Boot", Indent + 2);
        if (NT_SUCCESS(Status))
            Status = ShowResources(&Allocated, Query->Output, L"Allocated", Indent + 2);
    }
Done:
    Free(Boot.Info);
    Free(Allocated.Info);
    Free(Service);
    Free(Ids[0]);
    Free(Ids[1]);
    return Status;
}

static NTSTATUS
RelatedDevice(PCWSTR Path, ULONG Relation, PWSTR *Result)
{
    PLUGPLAY_CONTROL_RELATED_DEVICE_DATA Data;
    ULONG Size = 256 * sizeof(WCHAR);
    NTSTATUS Status;

    Status = RtlInitUnicodeStringEx(&Data.TargetDeviceInstance, Path);
    if (!NT_SUCCESS(Status))
        return Status;
    Data.Relation = Relation;
    for (;;)
    {
        Data.RelatedDeviceInstance = Alloc(Size + sizeof(WCHAR));
        if (!Data.RelatedDeviceInstance)
            return STATUS_NO_MEMORY;
        Data.RelatedDeviceInstanceLength = Size;
        Status = NtPlugPlayControl(PlugPlayControlGetRelatedDevice, &Data, sizeof(Data));
        if (NT_SUCCESS(Status) && Data.RelatedDeviceInstanceLength)
        {
            *Result = Data.RelatedDeviceInstance;
            return STATUS_SUCCESS;
        }
        Free(Data.RelatedDeviceInstance);
        if (NT_SUCCESS(Status))
            return STATUS_NO_SUCH_DEVICE;
        if (Status != STATUS_BUFFER_TOO_SMALL)
            return Status;
        Size *= 2;
    }
}

static NTSTATUS
EnumerateTree(PPNP_QUERY Query, HANDLE Root, PPNP_BRANCH Branch)
{
    PNP_BRANCH Child = {Branch, NULL, Branch->Indent + 2, FALSE};
    HANDLE Key;
    PWSTR Path, Current;
    NTSTATUS Status;

    Status = OpenSubKey(Root, Branch->Path, KEY_QUERY_VALUE, &Key);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND)
        Key = NULL;
    else if (!NT_SUCCESS(Status))
        return Status;
    Status = ShowInstance(Query, Key, Branch->Path, Branch);
    if (Key)
        NtClose(Key);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = RelatedDevice(Branch->Path, PNP_GET_CHILD_DEVICE, &Path);
    while (NT_SUCCESS(Status))
    {
        Current = Path;
        Child.Path = Current;
        Child.Printed = FALSE;
        Status = EnumerateTree(Query, Root, &Child);
        if (NT_SUCCESS(Status))
            Status = RelatedDevice(Current, PNP_GET_SIBLING_DEVICE, &Path);
        Free(Current);
    }
    return Status == STATUS_NO_SUCH_DEVICE ? STATUS_SUCCESS : Status;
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
            Status =
                Depth == 2 ? ShowInstance(Query, Child, Name, NULL) : EnumerateDevices(Query, Child, Name, Depth + 1);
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
    PNP_BRANCH Root = {NULL, L"" REGSTR_VAL_ROOT_DEVNODE, 0, FALSE};
    NTSTATUS Status;
    HANDLE Key;
    ULONG Index;

    for (Index = 1; Index < Count && Args[Index][0] == L'/'; ++Index)
    {
        if (Equal(Args[Index], L"/v"))
            Query.Verbose = TRUE;
        else if (Equal(Args[Index], L"/problems"))
            Query.Problems = TRUE;
        else if (Equal(Args[Index], L"/inactive"))
            Query.Inactive = TRUE;
        else if (Equal(Args[Index], L"/unbound"))
            Query.Unbound = TRUE;
        else if (Equal(Args[Index], L"/resources"))
            Query.Resources = TRUE;
        else if (Equal(Args[Index], L"/tree"))
            Query.Tree = TRUE;
        else
            return STATUS_INVALID_PARAMETER;
    }
    Query.Output = Io->Output;
    Query.Count = Count - Index;
    Query.Args = Args + Index;
    Status = OpenRegistryKey(&Key, L"HKLM\\" REGSTR_PATH_SYSTEMENUM, KEY_ENUMERATE_SUB_KEYS, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Query.Tree)
        Status = EnumerateTree(&Query, Key, &Root);
    else
    {
        Status = Print(Io->Output, L"Device ID                 PCI CC Service      State    Code BootIRQ   IRQ\r\n");
        if (NT_SUCCESS(Status))
            Status = EnumerateDevices(&Query, Key, L"", 0);
    }
    NtClose(Key);
    if (NT_SUCCESS(Status))
        Status = Print(Io->Output, L"%lu/%lu devices\r\n", Query.Shown, Query.Total);
    return Status;
}
