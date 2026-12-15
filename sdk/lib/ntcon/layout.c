/*
 * PROJECT:     ReactOS Native Console
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Per-console keyboard layout selection
 */

#include "ntconp.h"

#define US_LAYOUT  0x00000409
#define JIS_LAYOUT 0x00000411
#define DEFAULT_USER L"\\Registry\\User\\.Default\\Keyboard Layout\\"

typedef struct _KEY_LAYOUT
{
    struct _KEY_LAYOUT *Next;
    ULONG Index;
    ULONG Id;
} KEY_LAYOUT, *PKEY_LAYOUT;

static ULONG
ParseLayoutId(
    _In_reads_(Length) PCWSTR Text,
    _In_ SIZE_T Length)
{
    ULONG Id = 0, Digit;

    if (Length != 8)
        return 0;

    while (Length--)
    {
        if (*Text >= L'0' && *Text <= L'9')
            Digit = *Text - L'0';
        else if (*Text >= L'a' && *Text <= L'f')
            Digit = *Text - L'a' + 10;
        else if (*Text >= L'A' && *Text <= L'F')
            Digit = *Text - L'A' + 10;
        else
            return 0;
        Id = (Id << 4) | Digit;
        ++Text;
    }
    return Id;
}

VOID
NtConSetLayoutOption(
    _Inout_ PKEY_STATE State,
    _In_reads_(Length) PCWSTR Option,
    _In_ SIZE_T Length)
{
    ULONG Id;

    if (Length == 3 && !_wcsnicmp(Option, L"JIS", Length))
        Id = JIS_LAYOUT;
    else if (Length == 2 && !_wcsnicmp(Option, L"US", Length))
        Id = US_LAYOUT;
    else
        Id = ParseLayoutId(Option, Length);
    if (Id)
        State->Override = Id;
}

static NTSTATUS NTAPI
ReadString(
    _In_ PWSTR Name,
    _In_ ULONG Type,
    _In_ PVOID Data,
    _In_ ULONG Size,
    _In_ PVOID Context,
    _In_ PVOID EntryContext)
{
    PUNICODE_STRING String = Context;

    if (Type != REG_SZ || Size % sizeof(WCHAR))
        return STATUS_OBJECT_TYPE_MISMATCH;
    if (Size && !((PWCHAR)Data)[Size / sizeof(WCHAR) - 1])
        Size -= sizeof(WCHAR);
    if (!Size || Size >= String->MaximumLength)
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(String->Buffer, Data, Size);
    String->Length = (USHORT)Size;
    String->Buffer[Size / sizeof(WCHAR)] = UNICODE_NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS
QueryString(
    _In_ ULONG Root,
    _In_ PCWSTR Path,
    _In_ PWSTR Name,
    _Out_writes_bytes_(Size) PWSTR Buffer,
    _In_ USHORT Size)
{
    RTL_QUERY_REGISTRY_TABLE Query[2] = {{0}};
    UNICODE_STRING String;

    RtlInitEmptyUnicodeString(&String, Buffer, Size);
    Query[0].QueryRoutine = ReadString;
    Query[0].Flags = RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_NOEXPAND;
    Query[0].Name = Name;
    return RtlQueryRegistryValues(Root, Path, Query, &String, NULL);
}

static NTSTATUS
AddLayout(
    _Inout_ PKEY_STATE State,
    _In_ ULONG Index,
    _In_ ULONG Id)
{
    PKEY_LAYOUT *Link = &State->Layouts, Entry;

    /* Preload value names are numeric, independent of registry enumeration order. */
    while (*Link && (*Link)->Index < Index)
        Link = &(*Link)->Next;
    if (*Link && (*Link)->Index == Index)
        return STATUS_SUCCESS;

    Entry = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Entry));
    if (!Entry)
        return STATUS_NO_MEMORY;
    Entry->Index = Index;
    Entry->Id = Id;
    Entry->Next = *Link;
    *Link = Entry;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
ReadPreload(
    _In_ PWSTR Name,
    _In_ ULONG Type,
    _In_ PVOID Data,
    _In_ ULONG Size,
    _In_ PVOID Context,
    _In_ PVOID EntryContext)
{
    PKEY_STATE State = Context;
    ULONG Index = 0, Digit, Id, Substitute;
    WCHAR Klid[9], Replacement[9];
    ULONG Root = PtrToUlong(EntryContext);

    if (Type != REG_SZ || (Size != 8 * sizeof(WCHAR) && (Size != sizeof(Klid) || ((PWCHAR)Data)[8])))
        return STATUS_SUCCESS;
    while (*Name)
    {
        Digit = *Name++ - L'0';
        if (Digit > 9 || Index > (MAXULONG - Digit) / 10)
            return STATUS_SUCCESS;
        Index = Index * 10 + Digit;
    }
    Id = ParseLayoutId(Data, 8);
    if (!Index || !Id)
        return STATUS_SUCCESS;

    _snwprintf(Klid, RTL_NUMBER_OF(Klid), L"%08lx", Id);
    if (NT_SUCCESS(QueryString(
            Root, Root == RTL_REGISTRY_USER ? L"Keyboard Layout\\Substitutes" : DEFAULT_USER L"Substitutes", Klid,
            Replacement, sizeof(Replacement))))
    {
        Substitute = ParseLayoutId(Replacement, wcslen(Replacement));
        if (Substitute)
            Id = Substitute;
    }

    return AddLayout(State, Id == State->Override ? 0 : Index, Id);
}

static NTSTATUS
LoadLayoutModule(
    _In_ PCWSTR File,
    _Out_ PVOID *Module)
{
    WCHAR Directory[RTL_NUMBER_OF(SharedUserData->NtSystemRoot) + RTL_NUMBER_OF(L"\\System32")];
    UNICODE_STRING Dll;

    if (!*File || wcspbrk(File, L"\\/:"))
        return STATUS_OBJECT_NAME_INVALID;
    wcscpy(Directory, SharedUserData->NtSystemRoot);
    wcscat(Directory, L"\\System32");
    RtlInitUnicodeString(&Dll, File);
    return LdrLoadDll(Directory, NULL, &Dll, Module);
}

static NTSTATUS
ActivateLayout(
    _Inout_ PKEY_STATE State,
    _In_ ULONG Id)
{
    WCHAR Path[RTL_NUMBER_OF(L"Keyboard Layouts\\00000000")], File[MAX_PATH];
    ANSI_STRING Name = RTL_CONSTANT_STRING("KbdLayerDescriptor");
    ANSI_STRING Redirect = RTL_CONSTANT_STRING("KbdLayerRealDllFile");
    PKBDTABLES(NTAPI * Descriptor)(VOID);
    BOOL(NTAPI * RealFile)(ULONG_PTR, PWSTR, PVOID, PVOID);
    PVOID Module, RealModule;
    NTSTATUS Status;

    _snwprintf(Path, RTL_NUMBER_OF(Path), L"Keyboard Layouts\\%08lx", Id);
    Status = QueryString(RTL_REGISTRY_CONTROL, Path, L"Layout File", File, sizeof(File));
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LoadLayoutModule(File, &Module);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Japanese and Korean layouts select a hardware-specific layer. */
    if (NT_SUCCESS(LdrGetProcedureAddress(Module, &Redirect, 0, (PVOID *)&RealFile)) &&
        RealFile(Id, File, NULL, NULL) && NT_SUCCESS(LoadLayoutModule(File, &RealModule)))
    {
        LdrUnloadDll(Module);
        Module = RealModule;
    }

    Status = LdrGetProcedureAddress(Module, &Name, 0, (PVOID *)&Descriptor);
    if (!NT_SUCCESS(Status))
    {
        LdrUnloadDll(Module);
        return Status;
    }
    if (State->Module)
        LdrUnloadDll(State->Module);
    State->Module = Module;
    State->Layout = Descriptor();
    State->DeadKey = 0;
    State->KanaLock = FALSE;
    return STATUS_SUCCESS;
}

NTSTATUS
NtConLoadLayout(
    _Inout_ PKEY_STATE State)
{
    RTL_QUERY_REGISTRY_TABLE Query[2] = {{0}};
    PKEY_LAYOUT Entry;
    NTSTATUS Status;

    if (!State->Layouts)
    {
        Query[0].QueryRoutine = ReadPreload;
        Query[0].Flags = RTL_QUERY_REGISTRY_NOEXPAND;
        Query[0].EntryContext = UlongToPtr(RTL_REGISTRY_USER);
        RtlQueryRegistryValues(RTL_REGISTRY_USER, L"Keyboard Layout\\Preload", Query, State, NULL);
        if (!State->Layouts)
        {
            Query[0].EntryContext = UlongToPtr(RTL_REGISTRY_ABSOLUTE);
            RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, DEFAULT_USER L"Preload", Query, State, NULL);
        }
        if (State->Override && (!State->Layouts || State->Layouts->Id != State->Override))
        {
            Status = AddLayout(State, 0, State->Override);
            if (!NT_SUCCESS(Status))
                return Status;
        }
    }

    Entry = State->Active ? State->Active->Next : State->Layouts;
    for (;;)
    {
        if (!Entry && State->Active)
            Entry = State->Layouts;
        if (Entry == State->Active)
            break;

        if (NT_SUCCESS(ActivateLayout(State, Entry->Id)))
        {
            State->Active = Entry;
            return STATUS_SUCCESS;
        }
        Entry = Entry->Next;
    }
    if (State->Layout)
        return STATUS_SUCCESS;
    return ActivateLayout(State, US_LAYOUT);
}

VOID
NtConFreeLayouts(
    _Inout_ PKEY_STATE State)
{
    PKEY_LAYOUT Entry;

    if (State->Module)
        LdrUnloadDll(State->Module);
    while ((Entry = State->Layouts))
    {
        State->Layouts = Entry->Next;
        RtlFreeHeap(RtlGetProcessHeap(), 0, Entry);
    }
}
