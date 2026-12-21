/*
 * PROJECT:     ReactOS Advanced API
 * PURPOSE:     Manifest event provider registration and trace delivery
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <advapi32.h>
#define _EVNT_SOURCE_
#include <evntprov.h>
#include <wmistr.h>
#include <evntrace.h>
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>

typedef struct _TRACE_PROVIDER
{
    LIST_ENTRY Entry;
    REGHANDLE Handle;
    GUID Id;
    PENABLECALLBACK Callback;
    PVOID Context;
    TRACEHANDLE Session;
    UCHAR Level;
    ULONGLONG Any, All;
    PBYTE Traits;
    USHORT TraitsSize;
} TRACE_PROVIDER;

typedef struct _TRACE_PACKET
{
    EVENT_TRACE_HEADER Header;
    EVENT_DESCRIPTOR Descriptor;
    GUID Activity, Related;
    USHORT TraitsSize;
} TRACE_PACKET;

static CRITICAL_SECTION ProviderLock;
static LIST_ENTRY Providers;
static REGHANDLE NextHandle;

VOID AdvapiInitializeProviders(VOID)
{
    InitializeCriticalSection(&ProviderLock);
    InitializeListHead(&Providers);
}

VOID AdvapiCleanupProviders(VOID)
{
    while (!IsListEmpty(&Providers))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Providers);
        TRACE_PROVIDER *Provider = CONTAINING_RECORD(Entry, TRACE_PROVIDER, Entry);
        if (Provider->Traits)
            RtlFreeHeap(RtlGetProcessHeap(), 0, Provider->Traits);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Provider);
    }
    DeleteCriticalSection(&ProviderLock);
}

static TRACE_PROVIDER *FindProvider(REGHANDLE Handle)
{
    PLIST_ENTRY Entry;
    for (Entry = Providers.Flink; Entry != &Providers; Entry = Entry->Flink)
    {
        TRACE_PROVIDER *Provider = CONTAINING_RECORD(Entry, TRACE_PROVIDER, Entry);
        if (Provider->Handle == Handle)
            return Provider;
    }
    return NULL;
}

ULONG WINAPI
EventRegister(LPCGUID Id, PENABLECALLBACK Callback, PVOID Context, PREGHANDLE Handle)
{
    TRACE_PROVIDER *Provider;
    if (!Id || !Handle)
        return ERROR_INVALID_PARAMETER;
    *Handle = 0;
    Provider = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Provider));
    if (!Provider)
        return ERROR_NOT_ENOUGH_MEMORY;
    Provider->Id = *Id;
    Provider->Callback = Callback;
    Provider->Context = Context;
    EnterCriticalSection(&ProviderLock);
    *Handle = Provider->Handle = ++NextHandle;
    InsertTailList(&Providers, &Provider->Entry);
    LeaveCriticalSection(&ProviderLock);
    return ERROR_SUCCESS;
}

ULONG WINAPI
EventUnregister(REGHANDLE Handle)
{
    TRACE_PROVIDER *Provider;
    EnterCriticalSection(&ProviderLock);
    Provider = FindProvider(Handle);
    if (Provider)
        RemoveEntryList(&Provider->Entry);
    LeaveCriticalSection(&ProviderLock);
    if (!Provider)
        return ERROR_INVALID_HANDLE;
    if (Provider->Traits)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Provider->Traits);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Provider);
    return ERROR_SUCCESS;
}

ULONG WINAPI
EventSetInformation(REGHANDLE Handle, ULONG Class, PVOID Data, ULONG Size)
{
    TRACE_PROVIDER *Provider;
    PBYTE Traits, Old;
    USHORT Length;

    /* EventProviderSetTraits consists of a length-prefixed metadata block
     * beginning with a NUL-terminated UTF-8 provider name. */
    if (Class != 2)
        return ERROR_NOT_SUPPORTED;
    if (!Data || Size < sizeof(Length) + 1 || Size > MAXUSHORT - sizeof(TRACE_PACKET))
        return ERROR_INVALID_PARAMETER;
    RtlCopyMemory(&Length, Data, sizeof(Length));
    if (Length != Size || !memchr((PBYTE)Data + sizeof(Length), 0, Size - sizeof(Length)))
        return ERROR_INVALID_PARAMETER;
    Traits = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Traits)
        return ERROR_NOT_ENOUGH_MEMORY;
    RtlCopyMemory(Traits, Data, Size);
    EnterCriticalSection(&ProviderLock);
    Provider = FindProvider(Handle);
    if (Provider)
    {
        Old = Provider->Traits;
        Provider->Traits = Traits;
        Provider->TraitsSize = Length;
    }
    else
        Old = Traits;
    LeaveCriticalSection(&ProviderLock);
    if (Old)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Old);
    return Provider ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

/* A local controller can direct a provider to a single kernel trace session. */
ULONG WINAPI
EnableTraceEx(LPCGUID Id, LPCGUID Source, TRACEHANDLE Session, ULONG Enable, UCHAR Level,
              ULONGLONG Any, ULONGLONG All, ULONG Property, PEVENT_FILTER_DESCRIPTOR Filter)
{
    PLIST_ENTRY Entry;
    REGHANDLE Last = 0, Limit;
    ULONG Result = ERROR_NOT_FOUND;

    if (!Id || !Session || Session > MAXULONG || Enable > 1)
        return ERROR_INVALID_PARAMETER;
    if (Property)
        return ERROR_NOT_SUPPORTED;

    EnterCriticalSection(&ProviderLock);
    Limit = NextHandle;
    for (Entry = Providers.Flink; Entry != &Providers; Entry = Entry->Flink)
    {
        TRACE_PROVIDER *Provider = CONTAINING_RECORD(Entry, TRACE_PROVIDER, Entry);
        if (Provider->Handle <= Last || Provider->Handle > Limit || !IsEqualGUID(Id, &Provider->Id))
            continue;
        if (Provider->Session && Provider->Session != Session)
        {
            Result = ERROR_BUSY;
            break;
        }
        Provider->Session = Enable ? Session : 0;
        Provider->Level = Level;
        Provider->Any = Any;
        Provider->All = All;
        Result = ERROR_SUCCESS;
        if (Provider->Callback)
        {
            /* The callback may unregister itself or another provider. */
            Last = Provider->Handle;
            Provider->Callback(Source, Enable, Level, Any, All, Filter, Provider->Context);
            Entry = &Providers;
        }
    }
    LeaveCriticalSection(&ProviderLock);
    return Result;
}

static BOOLEAN
ProviderMatches(TRACE_PROVIDER *Provider, UCHAR Level, ULONGLONG Keyword)
{
    return Provider && Provider->Session && (!Provider->Level || Level <= Provider->Level) &&
           (!Keyword || (((Keyword & Provider->Any) || !Provider->Any) &&
                         (Keyword & Provider->All) == Provider->All));
}

BOOLEAN WINAPI
EventProviderEnabled(REGHANDLE Handle, UCHAR Level, ULONGLONG Keyword)
{
    BOOLEAN Result;
    EnterCriticalSection(&ProviderLock);
    Result = ProviderMatches(FindProvider(Handle), Level, Keyword);
    LeaveCriticalSection(&ProviderLock);
    return Result;
}

BOOLEAN WINAPI
EventEnabled(REGHANDLE Handle, PCEVENT_DESCRIPTOR Descriptor)
{
    return Descriptor && EventProviderEnabled(Handle, Descriptor->Level, Descriptor->Keyword);
}

ULONG WINAPI
EventActivityIdControl(ULONG Code, LPGUID Activity)
{
    GUID Previous, NewId;
    RPC_STATUS Status;
#if NTDDI_VERSION >= NTDDI_LONGHORN
    GUID *Current = &NtCurrentTeb()->ActivityId;
#else
    /* ActivityId occupies the end of the first thirteen instrumentation slots. */
    GUID *Current = (GUID *)&NtCurrentTeb()->Instrumentation[13 - sizeof(GUID) / sizeof(PVOID)];
#endif
    if (!Activity)
        return ERROR_INVALID_PARAMETER;
    Previous = *Current;
    switch (Code)
    {
        case EVENT_ACTIVITY_CTRL_GET_ID:
            *Activity = Previous;
            break;
        case EVENT_ACTIVITY_CTRL_SET_ID:
        case EVENT_ACTIVITY_CTRL_GET_SET_ID:
            *Current = *Activity;
            if (Code == EVENT_ACTIVITY_CTRL_GET_SET_ID)
                *Activity = Previous;
            break;
        case EVENT_ACTIVITY_CTRL_CREATE_ID:
        case EVENT_ACTIVITY_CTRL_CREATE_SET_ID:
            Status = UuidCreate(&NewId);
            if (Status != RPC_S_OK && Status != RPC_S_UUID_LOCAL_ONLY)
                return Status;
            if (Code == EVENT_ACTIVITY_CTRL_CREATE_SET_ID)
            {
                *Current = NewId;
                *Activity = Previous;
            }
            else
                *Activity = NewId;
            break;
        default:
            return ERROR_INVALID_PARAMETER;
    }
    return ERROR_SUCCESS;
}

ULONG WINAPI
EventWriteEx(REGHANDLE Handle, PCEVENT_DESCRIPTOR Descriptor, ULONG64 Filter, ULONG Flags,
             LPCGUID Activity, LPCGUID Related, ULONG Count, PEVENT_DATA_DESCRIPTOR Data)
{
    ULONG Index, Size = sizeof(TRACE_PACKET);
    EVENT_DATA_DESCRIPTOR Descriptors[MAX_EVENT_DATA_DESCRIPTORS];
    TRACE_PROVIDER *Provider;
    TRACE_PACKET *Packet;
    PBYTE Bytes;
    GUID Id;
    ULONG Session;
    NTSTATUS Status;

    if (!Descriptor || Count > MAX_EVENT_DATA_DESCRIPTORS || (Count && !Data))
        return ERROR_INVALID_PARAMETER;
    EnterCriticalSection(&ProviderLock);
    Provider = FindProvider(Handle);
    if (!ProviderMatches(Provider, Descriptor->Level, Descriptor->Keyword))
    {
        LeaveCriticalSection(&ProviderLock);
        return Provider ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
    }
    Id = Provider->Id;
    Session = (ULONG)Provider->Session;
    LeaveCriticalSection(&ProviderLock);
    if (Flags || Filter)
        return ERROR_NOT_SUPPORTED;

    if (Count)
        RtlCopyMemory(Descriptors, Data, Count * sizeof(*Descriptors));
    Data = Descriptors;
    for (Index = 0; Index < Count; Index++)
    {
        if (Data[Index].Size > MAXUSHORT - Size)
            return ERROR_ARITHMETIC_OVERFLOW;
        if (Data[Index].Size && !Data[Index].Ptr)
            return ERROR_INVALID_PARAMETER;
        Size += Data[Index].Size;
    }
    EnterCriticalSection(&ProviderLock);
    Provider = FindProvider(Handle);
    if (!Provider || Provider->TraitsSize > MAXUSHORT - Size)
    {
        LeaveCriticalSection(&ProviderLock);
        return Provider ? ERROR_ARITHMETIC_OVERFLOW : ERROR_INVALID_HANDLE;
    }
    Size += Provider->TraitsSize;
    Packet = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (Packet && Provider->TraitsSize)
    {
        Packet->TraitsSize = Provider->TraitsSize;
        RtlCopyMemory(Packet + 1, Provider->Traits, Provider->TraitsSize);
    }
    LeaveCriticalSection(&ProviderLock);
    if (!Packet)
        return ERROR_NOT_ENOUGH_MEMORY;
    Packet->Header.Size = Size;
    Packet->Header.Guid = Id;
    Packet->Header.Class.Level = Descriptor->Level;
    Packet->Header.Class.Type = Descriptor->Opcode;
    Packet->Header.Class.Version = Descriptor->Version;
    Packet->Header.ThreadId = GetCurrentThreadId();
    Packet->Header.ProcessId = GetCurrentProcessId();
    NtQuerySystemTime(&Packet->Header.TimeStamp);
    Packet->Descriptor = *Descriptor;
    if (Activity)
        Packet->Activity = *Activity;
    else
        EventActivityIdControl(EVENT_ACTIVITY_CTRL_GET_ID, &Packet->Activity);
    if (Related)
        Packet->Related = *Related;

    Bytes = (PBYTE)(Packet + 1) + Packet->TraitsSize;
    for (Index = 0; Index < Count; Index++)
    {
        if (Data[Index].Size)
            RtlCopyMemory(Bytes, (PVOID)(ULONG_PTR)Data[Index].Ptr, Data[Index].Size);
        Bytes += Data[Index].Size;
    }
    Status = NtTraceEvent(Session, 0, Size, &Packet->Header);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Packet);
    return RtlNtStatusToDosError(Status);
}

ULONG WINAPI
EventWriteTransfer(REGHANDLE Handle, PCEVENT_DESCRIPTOR Descriptor, LPCGUID Activity,
                   LPCGUID Related, ULONG Count, PEVENT_DATA_DESCRIPTOR Data)
{
    return EventWriteEx(Handle, Descriptor, 0, 0, Activity, Related, Count, Data);
}

ULONG WINAPI
EventWrite(REGHANDLE Handle, PCEVENT_DESCRIPTOR Descriptor, ULONG Count, PEVENT_DATA_DESCRIPTOR Data)
{
    return EventWriteTransfer(Handle, Descriptor, NULL, NULL, Count, Data);
}

ULONG WINAPI
EventWriteString(REGHANDLE Handle, UCHAR Level, ULONGLONG Keyword, PCWSTR String)
{
    EVENT_DESCRIPTOR Descriptor = {0};
    EVENT_DATA_DESCRIPTOR Data;
    SIZE_T Length;

    if (!String)
        return ERROR_INVALID_PARAMETER;
    Length = wcslen(String) + 1;
    if (Length > MAXUSHORT / sizeof(WCHAR))
        return ERROR_ARITHMETIC_OVERFLOW;
    Descriptor.Level = Level;
    Descriptor.Keyword = Keyword;
    EventDataDescCreate(&Data, String, Length * sizeof(WCHAR));
    return EventWrite(Handle, &Descriptor, 1, &Data);
}

/* This provider table contains registrations made by the calling process. */
ULONG WINAPI
EnumerateTraceGuidsEx(TRACE_QUERY_INFO_CLASS Class, PVOID Input, ULONG InputSize,
                      PVOID Output, ULONG OutputSize, PULONG Required)
{
    PLIST_ENTRY Entry, Previous;
    TRACE_GUID_INFO *Header = Output;
    TRACE_PROVIDER_INSTANCE_INFO *Last = NULL;
    GUID Query;
    ULONG Size = 0, Count = 0;
    BOOL Details = Class == TraceGuidQueryInfo;

    if (!Required || (!Output && OutputSize))
        return ERROR_INVALID_PARAMETER;
    if (Details)
    {
        if (!Input || InputSize != sizeof(Query))
            return ERROR_INVALID_PARAMETER;
        RtlCopyMemory(&Query, Input, sizeof(Query));
        Size = sizeof(*Header);
    }
    else if (Class != TraceGuidQueryList && Class != TraceGuidQueryProcess)
        return ERROR_NOT_SUPPORTED;

    EnterCriticalSection(&ProviderLock);
    for (Entry = Providers.Flink; Entry != &Providers; Entry = Entry->Flink)
    {
        TRACE_PROVIDER *Provider = CONTAINING_RECORD(Entry, TRACE_PROVIDER, Entry);
        ULONG Length;

        if (Details)
        {
            if (!IsEqualGUID(&Query, &Provider->Id))
                continue;
            Length = sizeof(*Last) + (Provider->Session ? sizeof(TRACE_ENABLE_INFO) : 0);
        }
        else
        {
            for (Previous = Providers.Flink; Previous != Entry; Previous = Previous->Flink)
            {
                TRACE_PROVIDER *Other = CONTAINING_RECORD(Previous, TRACE_PROVIDER, Entry);
                if (IsEqualGUID(&Other->Id, &Provider->Id))
                    break;
            }
            if (Previous != Entry)
                continue;
            Length = sizeof(GUID);
        }

        if (Size > MAXULONG - Length)
        {
            LeaveCriticalSection(&ProviderLock);
            return ERROR_ARITHMETIC_OVERFLOW;
        }
        if (Size + Length <= OutputSize)
        {
            PBYTE Data = (PBYTE)Output + Size;
            if (Details)
            {
                TRACE_PROVIDER_INSTANCE_INFO *Instance = (TRACE_PROVIDER_INSTANCE_INFO *)Data;
                if (Last)
                    Last->NextOffset = Data - (PBYTE)Last;
                Last = Instance;
                RtlZeroMemory(Data, Length);
                Instance->Pid = GetCurrentProcessId();
                if (Provider->Session)
                {
                    TRACE_ENABLE_INFO *Enable = (TRACE_ENABLE_INFO *)(Instance + 1);
                    Instance->EnableCount = 1;
                    Enable->IsEnabled = TRUE;
                    Enable->Level = Provider->Level;
                    Enable->LoggerId = (USHORT)Provider->Session;
                    Enable->MatchAnyKeyword = Provider->Any;
                    Enable->MatchAllKeyword = Provider->All;
                }
            }
            else
                RtlCopyMemory(Data, &Provider->Id, Length);
        }
        ++Count;
        Size += Length;
    }
    LeaveCriticalSection(&ProviderLock);

    *Required = Size;
    if (Details && !Count)
        return ERROR_NOT_FOUND;
    if (Size > OutputSize)
        return ERROR_INSUFFICIENT_BUFFER;
    if (Details)
    {
        Header->InstanceCount = Count;
        Header->Reserved = 0;
    }
    return ERROR_SUCCESS;
}
